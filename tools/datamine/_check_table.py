import io
import re

p = r"C:\Users\wang\Desktop\R3nzSkin\R3nzSkin\SkinTable.gen.hpp"
raw = open(p, "rb").read()
s = raw.decode("utf-8-sig")
print("bytes      :", len(raw))
print("has BOM    :", raw.startswith(b"\xef\xbb\xbf"))

row_re = re.compile(
    r'\{ "([^"]*)", "([^"]*)", (\d+), "([^"]*)", (-?\d+), "([^"]*)" \}'
)
rows = row_re.findall(s)
print("parsed rows:", len(rows))

chromas = [r for r in rows if int(r[4]) >= 0]
print("chroma rows:", len(chromas))

print("\nfirst 5 rows:")
for r in rows[:5]:
    print("  ", r)

# Distinct champions
champs = {r[0] for r in rows}
print("\ndistinct champion keys:", len(champs))
