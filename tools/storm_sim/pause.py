"""Hold a long run while a short check uses the cores: pause.py hold|go <exe name>"""
import ctypes, subprocess, sys
out = subprocess.run(["tasklist", "/fi", f"imagename eq {sys.argv[2]}", "/fo", "csv", "/nh"], capture_output=True, text=True).stdout
for line in out.splitlines():
    if line.startswith('"'):
        pid = int(line.split('","')[1]); h = ctypes.windll.kernel32.OpenProcess(0x0800, False, pid)
        f = ctypes.windll.ntdll.NtSuspendProcess if sys.argv[1] == "hold" else ctypes.windll.ntdll.NtResumeProcess
        f.argtypes = [ctypes.c_void_p]; print(sys.argv[1], pid, f(h))
