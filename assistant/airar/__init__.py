# SPDX-License-Identifier: Apache-2.0
"""AIRA-R lite: AIROX-R's assistant on the robot computer.

It turns what a person types into goals and requests for Core's apps,
through a permission broker and a grounding guard that are enforced in code.
The model never closes a control loop: the navigator and the base controller
do the moving, and the base enforces its own limits.
"""
