# Security policy

AIROX-R controls physical machines, so we treat security problems as safety
problems.

## Reporting a vulnerability

Please **do not open a public issue**. Report it privately through GitHub's
private vulnerability reporting: on the repository page, open the
**Security** tab and choose **Report a vulnerability**.

Include what you found, how to reproduce it, which variant and version it
affects, and what an attacker could do with it.

We aim to acknowledge a report within 7 days and to agree a disclosure date
with you. We will credit you in the advisory unless you prefer otherwise.

## Supported versions

AIROX-R has not made a release yet. Until v0.1, only the `main` branch
receives fixes.

## Scope

Especially in scope:

- Ways to run an action the permission broker should have refused, or to
  skip confirmation or arming.
- Ways to alter or delete action log entries without detection.
- Flaws in signature checks for tokens, images or update manifests.
- Ways for the AI assistant to act on input it should have treated as data.

AIROX-R is not certified for any safety use. Physical emergency stops must
stay in hardware, outside any software, including this one.
