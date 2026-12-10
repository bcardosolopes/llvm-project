"""Gate the .cir_opportunity join key and the two layers' refcount parity.

Usage: check-opt-record-func-key.py <section-dump> <expected-mangled-name>...

The section can hold TWO concatenated JSON documents (the aggregate counter doc
written by -fclangir-opt-evaluate-only and the per-site record doc written by
-fclangir-emit-pass-remarks=embed), which is why this is a script and not a
python3 -c one-liner in a RUN line.

Two invariants, both of which regressed silently before they were checked:

  1. Every per-site record names its enclosing function. Without that field the
     records join to the -fstd-lib-stats API census only at LIBRARY granularity
     -- the ceiling a whole-app join ran into.

  2. cir-refcount-opt's two layers agree. Its per-site missed records used to be
     gated on -fclangir-emit-pass-remarks while its counters were not, so the
     section reported 58,841 rejects in one layer and 8,761 (15%) in the other
     on the same build. Equality here is what keeps that from coming back.
"""
import json
import sys

sect, expected = sys.argv[1], sys.argv[2:]

text = open(sect).read()
dec = json.JSONDecoder()
docs, i = [], 0
while i < len(text):
    while i < len(text) and text[i].isspace():
        i += 1
    if i >= len(text):
        break
    doc, i = dec.raw_decode(text, i)
    docs.append(doc)

persite = [d for d in docs if "records" in d]
aggregate = [d for d in docs if d.get("kind") == "aggregate"]
assert persite, "no per-site document in %s (docs: %d)" % (sect, len(docs))

records = [r for d in persite for r in d["records"]]
assert records, "per-site document carries no records"

for d in persite:
    assert d["version"] == 2, "per-site schema must be version 2, got %r" % (
        d["version"],)

# 1. the join key -----------------------------------------------------------
missing = [r for r in records if not r.get("func")]
assert not missing, "%d of %d records have no enclosing function, e.g. %r" % (
    len(missing), len(records), missing[0])

names = {r["func"] for r in records}
for want in expected:
    assert want in names, "expected a record inside %s; got %s" % (
        want, sorted(names))

# 2. refcount layer parity --------------------------------------------------
if aggregate:
    for agg in aggregate:
        for p in agg.get("passes", []):
            if p.get("pass") != "cir-refcount-opt":
                continue
            want = sum(int(b.get("count", 0)) for b in p.get("rejects", []))
            got = len([r for r in records
                       if r.get("pass") == "cir-refcount-opt"
                       and r.get("kind") == "missed"])
            assert want == got, (
                "cir-refcount-opt layers disagree: aggregate counts %d rejects, "
                "per-site carries %d records" % (want, got))

print("opt-record func key + layer parity passed (%d records)" % len(records))
