"""İndirme sınaması için huysuz sunucu. Kullanım: sunucu.py <kapı> <dosya>"""
import http.server, random, re, sys, threading, time
DATA = random.Random(5).randbytes(37 * 2**20 + 12345)
open(sys.argv[2], "wb").write(DATA)
served, hits, lock = [0], {}, threading.Lock()


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def reply(self, code, body=b"", **headers):
        self.send_response(code)
        for k, v in headers.items():
            self.send_header(k.replace("_", "-"), v)
        self.send_header("Content-Length", len(body))
        self.end_headers()
        step = 65536
        for i in range(0, len(body), step):
            self.wfile.write(body[i:i + step])
            with lock:
                served[0] += len(body[i:i + step])
            if self.path == "/yavas":
                time.sleep(0.03)
            if self.path == "/kopuk" and i > 2**20 and random.random() < 0.02:
                self.connection.close()
                raise OSError

    def do_GET(self):
        with lock:
            n = hits[self.path] = hits.get(self.path, 0) + 1
        try:
            if self.path == "/sayac":
                return self.reply(200, str(served[0]).encode())
            if self.path == "/yok":
                return self.reply(404)
            if self.path == "/mesgul" and n % 3 == 0:
                return self.reply(503)
            r = re.match(r"bytes=(\d+)-(\d+)", self.headers.get("Range", ""))
            if self.path == "/tek" or not r:
                return self.reply(200, DATA)
            tag = '"eski"' if self.path == "/degisen" and n < 4 else '"1"'
            if self.headers.get("If-Range", tag) != tag:
                return self.reply(200, DATA, ETag=tag)
            a, b = int(r[1]), min(int(r[2]), len(DATA) - 1)
            extra = {} if self.path == "/etiketsiz" else {"ETag": tag}
            self.reply(206, DATA[a:b + 1], Content_Range=f"bytes {a}-{b}/{len(DATA)}", **extra)
        except OSError:
            self.close_connection = True


http.server.ThreadingHTTPServer(("127.0.0.1", int(sys.argv[1])), Handler).serve_forever()
