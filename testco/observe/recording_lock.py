"""Appending to a recording file the way retention (optum recordings, Core/src/retention.cpp) expects: under
flock(LOCK_EX), one line at a time. Retention holds the same lock from reading a file to swapping its
replacement in; a writer that waited meanwhile finds the path now names the new file, and reopens it, so its
line lands in the file that stays, never in the one being replaced."""
import fcntl
import os


def append_line(path, line):
    """Appends one line (a newline added) to path, created if missing, under the recordings' lock."""
    data = (line if line.endswith("\n") else line + "\n").encode("utf-8")
    for _ in range(10):
        fd = os.open(path, os.O_WRONLY | os.O_APPEND | os.O_CREAT | os.O_CLOEXEC, 0o644)
        try:
            fcntl.flock(fd, fcntl.LOCK_EX)
            try:
                same = os.fstat(fd).st_ino == os.stat(path).st_ino
            except FileNotFoundError:
                same = False
            if not same:  # swapped (or removed) while we waited: write to what the path names now
                continue
            view = memoryview(data)
            while view:
                view = view[os.write(fd, view):]
            return
        finally:
            os.close(fd)  # the lock goes with it
    raise OSError(f"{path}: kept being replaced while appending")
