#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# An FTP server that answers as a Vita's does, for testing src/fetch.cpp: server.py PORT FOLDER [--cut BYTES] [--no-rest]
# FOLDER holds ux0/ and so on. --cut drops everything after that many bytes, again and again; --no-rest can't carry on in the middle.
import os, socket, sys, threading
port, root = int(sys.argv[1]), sys.argv[2]
cut = int(sys.argv[sys.argv.index("--cut") + 1]) if "--cut" in sys.argv else 0
rest_ok = "--no-rest" not in sys.argv
def real(cwd, p):
    p = p if p.startswith("/") else cwd.rstrip("/") + "/" + p
    return p, os.path.join(root, *[x for x in p.replace(":", "").split("/") if x and x != ".."])
def serve(c):
    say = lambda s: c.sendall((s + "\r\n").encode()); cwd, rest, wait = "/", 0, None; say("220 FTPVita Server ready.")
    try:
        for line in c.makefile("r", encoding="utf-8", newline="\r\n"):
            cmd, _, arg = line.strip().partition(" "); cmd = cmd.upper()
            if cmd == "USER": say("331 Username OK, need password b0ss.")
            elif cmd == "PASS": say("230 User logged in!")
            elif cmd == "TYPE": say("200 Okay")
            elif cmd == "CWD":
                p, f = real(cwd, arg)
                if os.path.isdir(f): cwd = p; say("250 Requested file action okay, completed.")
                else: say("550 Invalid directory.")
            elif cmd == "PASV":
                wait = socket.socket(); wait.bind(("127.0.0.1", 0)); wait.listen(1); n = wait.getsockname()[1]; say(f"227 Entering Passive Mode (10,0,0,1,{n >> 8},{n & 255})")
            elif cmd == "REST" and rest_ok: rest = int(arg); say(f"350 Resuming at {rest}")
            elif cmd == "LIST":
                say("150 Opening ASCII mode data transfer for LIST."); d = wait.accept()[0]
                for n in sorted(os.listdir(real(cwd, "")[1])):
                    f = os.path.join(real(cwd, "")[1], n); k = os.path.isdir(f); d.sendall(f"{'d' if k else '-'}rwxr-xr-x 1 vita vita {0 if k else os.path.getsize(f)} Dec 30 19:26 {n + ':' if cwd == '/' else n}\r\n".encode())
                d.close(); say("226 Transfer complete.")
            elif cmd == "RETR":
                f = real(cwd, arg)[1]
                if not os.path.isfile(f): say("550 File not found."); continue
                say("150 Opening Image mode data transfer."); d = wait.accept()[0]; sent = 0
                with open(f, "rb") as i:
                    i.seek(rest); rest = 0
                    while b := i.read(65536):
                        d.sendall(b); sent += len(b)
                        if cut and sent > cut: d.close(); c.close(); return
                d.close(); say("226 Transfer completed.")
            else: say("502 Sorry, command not implemented. :(")
    except OSError: pass
s = socket.socket(); s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1); s.bind(("", port)); s.listen(8)
while True: threading.Thread(target=serve, args=(s.accept()[0],), daemon=True).start()
