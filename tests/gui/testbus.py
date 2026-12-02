"""A private D-Bus session bus for the GUI suites. AndView runs as a single instance on the
session bus: without this, a test launch would hand its file to the user's own AndView on the
real desktop instead of opening in Xephyr. Every suite, and every AndView it starts (they
inherit os.environ), uses this bus; it is stopped when the suite ends."""
import os, atexit, signal, subprocess


def private_bus():
    if os.environ.get('ANDVIEW_TEST_BUS'):
        return
    out = subprocess.run(['dbus-daemon', '--session', '--fork', '--print-address=1', '--print-pid=1'],
                         capture_output=True, text=True, check=True).stdout.split()
    addr, pid = out[0], int(out[1])
    os.environ['DBUS_SESSION_BUS_ADDRESS'] = addr
    os.environ['ANDVIEW_TEST_BUS'] = addr
    atexit.register(lambda: os.kill(pid, signal.SIGTERM))


private_bus()
