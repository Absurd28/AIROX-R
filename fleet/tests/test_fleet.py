# SPDX-License-Identifier: Apache-2.0
"""The fleet server against fake robots: stages, halts, approval, releases, the log."""
from __future__ import annotations

import json
from datetime import datetime, timedelta, timezone
from pathlib import Path

import pytest
from conftest import FORGER_SEED, FakeConfirmer, FakeRobot

from airoxr_fleet import config as fleet_config
from airoxr_fleet import release
from airoxr_fleet.fleetlog import FleetLog, verify
from airoxr_fleet.robots import BusRobot, RobotConfig
from airoxr_fleet.rollout import ConfirmerApprover, Policy, rollout

POLICY = Policy(soak_s=5.0, confirm_s=30.0, approval_s=5.0, status_s=3.0)


# ---- a release on disk ---------------------------------------------------------

@pytest.fixture
def repo(tmp_path):
    """Keys, a repository with releases 2.0.0 and 3.0.0, and the server's state."""
    keys, repo_dir = tmp_path / "keys", tmp_path / "repo"
    signers = release.make_keys(keys)
    root = release.init_repo(repo_dir, signers)
    for v in ("2.0.0", "3.0.0"):
        for kind in ("linux", "nano"):
            (tmp_path / f"{kind}-{v}").write_bytes(f"{kind} image {v} ".encode() * 300)
        release.add_release(repo_dir, signers, v, {k: tmp_path / f"{k}-{v}"
                                                   for k in ("linux", "nano")})
    return {"keys": keys, "repo": repo_dir, "root": root, "state": tmp_path / "state",
            "tmp": tmp_path}


def images_for(repo, version):
    return release.verify_release(repo["repo"], repo["root"], repo["state"], version,
                                  ("linux", "nano"))


# ---- a fleet of fake robots ------------------------------------------------------

class Fleet:
    def __init__(self, store, clock, repo, tmp_path, *, linux=None, nano=None, confirmer=None):
        self.clock = clock
        self.linux = FakeRobot(store, clock, **(linux or {}))
        self.nano = FakeRobot(store, clock, **(nano or {}))
        for v in ("2.0.0", "3.0.0"):
            imgs = images_for(repo, v)
            self.linux.images[imgs["linux"].sha256] = v
            self.nano.images[imgs["nano"].sha256] = v
        self.confirmer = confirmer or FakeConfirmer(store)
        self.log = FleetLog(tmp_path / "fleet.jsonl")
        self.robots = [
            (BusRobot(RobotConfig("rover-linux", "linux", "-", 1), self.linux.bus, clock, clock.sleep), 1, "linux"),
            (BusRobot(RobotConfig("rover-s3", "nano", "-", 2), self.nano.bus, clock, clock.sleep), 2, "nano"),
        ]
        self.approver = ConfirmerApprover(self.confirmer.bus, POLICY.approval_s)

    def run(self, images, version):
        return rollout(version, images, self.robots, self.approver, self.log, POLICY,
                       say=lambda s: None)

    def events(self):
        return [(e["event"], e["robot"]) for e in self.log.entries()]


def test_good_rollout_goes_stage_by_stage(store, clock, repo, tmp_path):
    f = Fleet(store, clock, repo, tmp_path)
    out = f.run(images_for(repo, "2.0.0"), "2.0.0")
    assert out.status == "done", out
    assert [(r.name, r.result, r.old, r.new) for r in out.robots] == [
        ("rover-linux", "updated", "1.0.0", "2.0.0"), ("rover-s3", "updated", "1.0.0", "2.0.0")]
    assert f.linux.version == "2.0.0" and f.nano.version == "2.0.0"
    ev = f.events()
    # The canary is done (soak included) before the second stage is asked anything.
    assert ev.index(("health/soak", "rover-linux")) < ev.index(("approval/asked", "rover-s3"))
    assert ev.index(("stage/done", None)) < ev.index(("approval/asked", "rover-s3"))
    assert ev[-1] == ("rollout/done", None)
    # One approval per install, each for exactly that robot's image.
    imgs = images_for(repo, "2.0.0")
    assert [(a, t) for a, t, _ in f.confirmer.asked] == [
        ("update/install", imgs["linux"].sha256), ("update/install", imgs["nano"].sha256)]
    assert verify(tmp_path / "fleet.jsonl").ok


def test_canary_that_rolls_back_halts_before_the_next_stage(store, clock, repo, tmp_path):
    f = Fleet(store, clock, repo, tmp_path, linux={"bad": {"3.0.0"}})
    out = f.run(images_for(repo, "3.0.0"), "3.0.0")
    assert out.status == "halted"
    assert "rover-linux" in out.why and "rolled-back" in out.why
    assert out.robots[1].result == "not-reached"
    assert f.nano.begins == 0 and f.nano.version == "1.0.0"   # never asked to install
    assert f.linux.version == "1.0.0"
    assert ("rollout/halted", None) in f.events()
    assert len(f.confirmer.asked) == 1


def test_second_stage_failure_halts_and_keeps_the_canary(store, clock, repo, tmp_path):
    f = Fleet(store, clock, repo, tmp_path, nano={"bad": {"3.0.0"}})
    out = f.run(images_for(repo, "3.0.0"), "3.0.0")
    assert out.status == "halted" and "rover-s3" in out.why
    assert out.robots[0].result == "updated" and f.linux.version == "3.0.0"   # no downgrade
    assert out.robots[1].result == "halted" and f.nano.version == "1.0.0"


def test_unhealthy_during_the_soak_halts(store, clock, repo, tmp_path):
    f = Fleet(store, clock, repo, tmp_path, linux={"health_event_after": 2.0})
    out = f.run(images_for(repo, "2.0.0"), "2.0.0")
    assert out.status == "halted"
    assert "health: event:health/watchdog" in out.robots[0].why
    assert f.nano.begins == 0


def test_robot_that_never_comes_back_halts(store, clock, repo, tmp_path):
    f = Fleet(store, clock, repo, tmp_path, linux={"silent_after_restart": True})
    out = f.run(images_for(repo, "2.0.0"), "2.0.0")
    assert out.status == "halted" and "no-confirm" in out.robots[0].why
    assert f.nano.begins == 0


def test_no_approval_installs_nothing(store, clock, repo, tmp_path):
    for answer in ("no", None):
        f = Fleet(store, clock, repo, tmp_path / str(answer),
                  confirmer=FakeConfirmer(store, answer=answer))
        out = f.run(images_for(repo, "2.0.0"), "2.0.0")
        assert out.status == "halted" and "approval" in out.robots[0].why
        assert f.linux.begins == 0 and f.nano.begins == 0


def test_rollout_policy_signs_only_the_releases_images(store, clock, repo, tmp_path):
    imgs = images_for(repo, "2.0.0")
    f = Fleet(store, clock, repo, tmp_path,
              confirmer=FakeConfirmer(store, targets=(imgs["linux"].sha256,)))
    out = f.run(imgs, "2.0.0")
    assert out.robots[0].result == "updated"
    assert out.status == "halted" and "approval: not-allowed" in out.robots[1].why
    assert f.nano.begins == 0


def test_a_robot_refuses_a_token_it_cannot_verify(store, clock, repo, tmp_path):
    f = Fleet(store, clock, repo, tmp_path, confirmer=FakeConfirmer(store, seed=FORGER_SEED))
    out = f.run(images_for(repo, "2.0.0"), "2.0.0")
    assert out.status == "halted" and "refused:bad-token" in out.robots[0].why
    assert f.linux.version == "1.0.0"


def test_unreachable_robot_halts(store, clock, repo, tmp_path):
    f = Fleet(store, clock, repo, tmp_path, linux={"answers": False})
    out = f.run(images_for(repo, "2.0.0"), "2.0.0")
    assert out.status == "halted" and "no /update/status" in out.robots[0].why


def test_robot_already_on_the_version_is_left_alone(store, clock, repo, tmp_path):
    f = Fleet(store, clock, repo, tmp_path, linux={"version": "2.0.0"})
    out = f.run(images_for(repo, "2.0.0"), "2.0.0")
    assert out.status == "done"
    assert out.robots[0].result == "already" and f.linux.begins == 0
    assert out.robots[1].result == "updated"


# ---- releases the server refuses ---------------------------------------------------

def test_tampered_image_is_refused(repo):
    target = repo["repo"] / "targets" / "nano" / "2.0.0"
    data = bytearray(target.read_bytes())
    data[10] ^= 0x01
    target.write_bytes(bytes(data))
    with pytest.raises(release.ReleaseError, match="does not match"):
        images_for(repo, "2.0.0")


def test_expired_timestamp_is_refused(repo, tmp_path):
    (tmp_path / "x").write_bytes(b"x" * 100)
    release.add_release(repo["repo"], release.load_keys(repo["keys"]), "4.0.0",
                        {"linux": tmp_path / "x", "nano": tmp_path / "x"},
                        timestamp_expires=datetime.now(timezone.utc) - timedelta(hours=1))
    with pytest.raises(release.ReleaseError, match="expired"):
        images_for(repo, "4.0.0")


def test_repository_signed_by_unknown_keys_is_refused(repo, tmp_path):
    other_keys, other_repo = tmp_path / "other-keys", tmp_path / "other-repo"
    signers = release.make_keys(other_keys)
    release.init_repo(other_repo, signers)
    (tmp_path / "y").write_bytes(b"y" * 100)
    release.add_release(other_repo, signers, "2.0.0", {"linux": tmp_path / "y",
                                                       "nano": tmp_path / "y"})
    with pytest.raises(release.ReleaseError, match="signed|verify"):
        release.verify_release(other_repo, repo["root"], tmp_path / "fresh-state", "2.0.0",
                               ("linux", "nano"))


def test_older_repository_is_refused_after_a_newer_one(repo, tmp_path):
    import shutil
    old = tmp_path / "old-repo"
    shutil.copytree(repo["repo"], old)
    (tmp_path / "z").write_bytes(b"z" * 100)
    release.add_release(repo["repo"], release.load_keys(repo["keys"]), "5.0.0",
                        {"linux": tmp_path / "z", "nano": tmp_path / "z"})
    images_for(repo, "5.0.0")  # the server has now seen the newer metadata
    with pytest.raises(release.ReleaseError):
        release.verify_release(old, repo["root"], repo["state"], "2.0.0", ("linux", "nano"))


def test_missing_release_and_labels(repo):
    with pytest.raises(release.ReleaseError, match="no linux/9.9.9"):
        images_for(repo, "9.9.9")
    with pytest.raises(release.ReleaseError, match="already released"):
        release.add_release(repo["repo"], release.load_keys(repo["keys"]), "2.0.0",
                            {"linux": repo["tmp"] / "linux-2.0.0"})
    with pytest.raises(release.ReleaseError, match="unknown kind"):
        release.add_release(repo["repo"], release.load_keys(repo["keys"]), "6.0.0",
                            {"toaster": repo["tmp"] / "linux-2.0.0"})


def test_keys_are_never_overwritten(repo):
    with pytest.raises(release.ReleaseError, match="not replacing"):
        release.make_keys(repo["keys"])


# ---- the fleet log --------------------------------------------------------------

def test_fleet_log_chain_and_tampering(tmp_path):
    path = tmp_path / "log.jsonl"
    log = FleetLog(path, clock=lambda: 1.0)
    for i in range(5):
        log.append("step", "r1", i=i)
    assert verify(path).ok and verify(path).entries == 5
    again = FleetLog(path, clock=lambda: 2.0)   # reopening continues the chain
    again.append("step", "r1", i=5)
    assert verify(path).entries == 6
    raw = bytearray(path.read_bytes())
    i = raw.index(b'"i":3')
    raw[i + 4] = ord("4")   # one changed byte
    path.write_bytes(bytes(raw))
    check = verify(path)
    assert not check.ok and check.bad_line == 4 and check.entries == 3
    with pytest.raises(ValueError, match="line 4"):
        FleetLog(path)
    # A removed line breaks the chain too.
    lines = (tmp_path / "log.jsonl").read_text().splitlines()
    good = tmp_path / "good.jsonl"
    FleetLog(good).append("a")
    FleetLog(good).append("b")
    FleetLog(good).append("c")
    kept = good.read_text().splitlines()
    good.write_text(kept[0] + "\n" + kept[2] + "\n")
    assert not verify(good).ok
    assert json.loads(lines[0])["prev"] == "0" * 64


# ---- fleet.toml ------------------------------------------------------------------

def test_fleet_config(tmp_path):
    p = tmp_path / "fleet.toml"
    p.write_text('[server]\nrouter = "tcp/127.0.0.1:7500"\n[rollout]\nsoak_s = 7\n'
                 '[[robot]]\nname = "a"\nkind = "linux"\nlocator = "tcp/x:1"\nstage = 1\n'
                 '[[robot]]\nname = "b"\nkind = "nano"\nlocator = "tcp/x:2"\nstage = 2\n')
    cfg = fleet_config.load(p)
    assert cfg.router == "tcp/127.0.0.1:7500" and cfg.policy.soak_s == 7
    assert [(r.name, r.stage) for r in cfg.robots] == [("a", 1), ("b", 2)]
    for bad in ('[server]\nrouter = "r"\n',
                '[server]\nrouter = "r"\n[[robot]]\nname = "a"\nkind = "toaster"\n'
                'locator = "l"\nstage = 1\n',
                '[server]\nrouter = "r"\n[[robot]]\nname = "a"\nkind = "linux"\n'
                'locator = "l"\nstage = 1\n[[robot]]\nname = "a"\nkind = "linux"\n'
                'locator = "l"\nstage = 2\n',
                '[[robot]]\nname = "a"\nkind = "linux"\nlocator = "l"\nstage = 1\n'):
        p.write_text(bad)
        with pytest.raises(fleet_config.ConfigError):
            fleet_config.load(p)


def test_cli_log_verify(tmp_path, capsys):
    from airoxr_fleet.cli import main
    log = FleetLog(tmp_path / "l.jsonl")
    log.append("x")
    assert main(["log", "verify", str(tmp_path / "l.jsonl")]) == 0
    assert "chain intact" in capsys.readouterr().out
    Path(tmp_path / "l.jsonl").write_text('{"seq": 0}\n')
    assert main(["log", "verify", str(tmp_path / "l.jsonl")]) == 1
