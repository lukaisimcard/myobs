"""GitHub API helper for myobs releases. Reads the token from git's credential manager.

python myobs/scripts/gh_api.py whoami
python myobs/scripts/gh_api.py GET /repos/OWNER/myobs
python myobs/scripts/gh_api.py POST /user/repos '{"name":"myobs"}'
python myobs/scripts/gh_api.py upload <upload_url_without_template> <file>
"""
import json, os, subprocess, sys, urllib.request, urllib.error


def token():
    out = subprocess.run(["git", "credential", "fill"], input="protocol=https\nhost=github.com\n\n",
                         capture_output=True, text=True).stdout
    for line in out.splitlines():
        if line.startswith("password="):
            return line[len("password="):]
    sys.exit("no GitHub credential stored for git")


def call(method, url, body=None, ctype="application/json", raw=None):
    """Uses curl.exe (Windows Schannel trust store; Python's bundled TLS fails on this machine)."""
    import tempfile
    if not url.startswith("http"):
        url = "https://api.github.com" + url
    data = raw if raw is not None else (json.dumps(body).encode() if body is not None else None)
    hdr_file = tempfile.NamedTemporaryFile(delete=False, suffix=".h").name
    cmd = ["curl.exe", "-sS", "-X", method, url, "-D", hdr_file,
           "-H", "Authorization: Bearer " + token(), "-H", "Accept: application/vnd.github+json",
           "-H", "User-Agent: myobs-release", "-w", "\n%{http_code}"]
    body_file = None
    if data is not None:
        body_file = tempfile.NamedTemporaryFile(delete=False, suffix=".b").name
        open(body_file, "wb").write(data)
        cmd += ["-H", "Content-Type: " + ctype, "--data-binary", "@" + body_file]
    out = subprocess.run(cmd, capture_output=True).stdout.decode("utf-8", "replace")
    txt, _, code = out.rpartition("\n")
    headers = {}
    for line in open(hdr_file, encoding="latin-1"):
        k, sep, v = line.partition(":")
        if sep:
            headers[k.strip()] = v.strip()
    os.remove(hdr_file)
    if body_file:
        os.remove(body_file)
    try:
        j = json.loads(txt) if txt.strip() else {}
    except ValueError:
        j = {"raw": txt[:500]}
    return int(code or 0), j, headers


if __name__ == "__main__":
    a = sys.argv[1:]
    if a[0] == "whoami":
        st, j, h = call("GET", "/user")
        print(st, j.get("login"), "scopes:", h.get("X-OAuth-Scopes"))
    elif a[0] == "upload":
        name = os.path.basename(a[2])
        with open(a[2], "rb") as f:
            st, j, _ = call("POST", a[1] + "?name=" + name, raw=f.read(), ctype="application/octet-stream")
        print(st, j.get("browser_download_url") or j)
    else:
        st, j, _ = call(a[0], a[1], json.loads(a[2]) if len(a) > 2 else None)
        print(st)
        print(json.dumps(j, indent=1)[:3000])
