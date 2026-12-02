"""Stops the AndView instances started by the tests: only those on the test display :7, never
the user's own AndView on the desktop. Usage: python3 tests/gui/stop_apps.py"""
import os, signal


def stop_test_apps():
    for pid in os.listdir('/proc'):
        if not pid.isdigit():
            continue
        try:
            with open(f'/proc/{pid}/comm') as f:
                if f.read().strip() != 'andview':
                    continue
            with open(f'/proc/{pid}/environ', 'rb') as f:
                env = f.read().split(b'\0')
        except OSError:
            continue
        if b'DISPLAY=:7' in env:
            try:
                os.kill(int(pid), signal.SIGTERM)
            except OSError:
                pass


if __name__ == '__main__':
    stop_test_apps()
