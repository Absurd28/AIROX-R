# SPDX-License-Identifier: Apache-2.0
"""AIROX-R's fleet server: signed releases (TUF), staged rollouts, a fleet action log.

The server coordinates; the robots decide. It never holds the operator key or
the firmware signing key: each install carries a token the operator's
confirmer signed for exactly that image, and a robot installs nothing without
one (and, on the ESP32-S3, nothing MCUboot's key did not sign).
"""
