#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0
"""Wait for the board and take it. Called by run.sh; not meant to be run by hand.

Usage: board_lock.py FD FILE WAIT_SECONDS ENDS WHAT

FD is FILE, opened by the calling shell. The lock belongs to that open file, not
to this program: it stays when this program ends, and the system releases it when
the shell and everything the shell started have ended, also after a crash or
kill. So there is never a stale lock to delete.

ENDS is "ends" for a command that finishes by itself, and "stays" for one that
runs until somebody closes it (a monitor or GDB). Nobody waits for the second
kind. WHAT is the text shown to those who wait.

Exit code 0: the board is ours. 1: it is not; the reason is on stderr.
"""
import fcntl
import os
import sys
import time


def holder(path: str) -> 'tuple[str, str]':
    """Who has the board: (ends or stays, description)."""
    try:
        with open(path, encoding='utf-8') as f:
            ends, _, what = f.read().strip().partition(' ')
    except OSError:
        ends, what = '', ''
    return ends, what or 'another run.sh command'


def main() -> int:
    fd, path, wait, ends, what = int(sys.argv[1]), sys.argv[2], float(sys.argv[3]), sys.argv[4], sys.argv[5]
    deadline = time.monotonic() + wait
    shown = seen = None
    while True:
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            break
        except BlockingIOError:
            pass
        who_ends, who = holder(path)
        # Seen twice, because a new holder writes its name just after taking the lock.
        if who_ends == 'stays' and who == seen:
            print(f'ERROR: the board is in use by {who}, which does not end by itself. '
                  'Close it and try again.', file=sys.stderr)
            return 1
        if time.monotonic() >= deadline:
            print(f'ERROR: the board is still in use by {who} after {wait:.0f} s. '
                  'BOARD_WAIT=<seconds> changes how long to wait.', file=sys.stderr)
            return 1
        if who != shown and who_ends != 'stays':
            print(f'Waiting for the board: in use by {who}', file=sys.stderr, flush=True)
            shown = who
        seen = who
        time.sleep(0.5)

    os.ftruncate(fd, 0)
    os.write(fd, f'{ends} {what}\n'.encode())
    if shown:
        print('The board is free, going on', file=sys.stderr, flush=True)
    return 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(130)
