"""Drive the REPL through a pseudo terminal and keep a small screen model."""
import os, pty, re, select, time

COLOURS = {"35": "num", "36": "lit", "1;34": "key", "32": "str", "90": "dim", "1;7": "match"}

class Terminal:
    def __init__(self, argv):
        self.pid, self.fd = pty.fork()
        if self.pid == 0:
            os.environ["TERM"] = "xterm"
            os.execv(argv[0], argv)
        self.rows, self.x, self.style = [[]], 0, ""
        self.read(1.0)

    def read(self, wait):
        data, end = b"", time.time() + wait
        while time.time() < end:
            r, _, _ = select.select([self.fd], [], [], 0.05)
            if not r:
                if data: break
                continue
            try: chunk = os.read(self.fd, 65536)
            except OSError: break
            if not chunk: break
            data += chunk
        self.feed(data.decode("utf-8", "replace"))

    def feed(self, text):
        i = 0
        while i < len(text):
            m = re.match(r"\x1b\[([0-9;]*)([A-Za-z])", text[i:])
            if m:
                arg, op = m.groups()
                if op == "K": del self.rows[-1][self.x:]
                elif op == "C": self.x += int(arg or 1)
                elif op == "m": self.style = COLOURS.get(arg, "")
                i += m.end()
                continue
            c = text[i]
            i += 1
            if c == "\r": self.x = 0
            elif c == "\n": self.rows.append([])
            else:
                row = self.rows[-1]
                while len(row) <= self.x: row.append((" ", ""))
                row[self.x] = (c, self.style)
                self.x += 1

    def send(self, text, wait=0.6):
        os.write(self.fd, text.encode())
        self.read(wait)

    def text(self):
        return "\n".join("".join(c for c, _ in r).rstrip() for r in self.rows)

    def close(self):
        try: os.write(self.fd, b"\x04")
        except OSError: pass
        self.read(0.5)
        os.close(self.fd)
        return os.waitpid(self.pid, 0)[1]
