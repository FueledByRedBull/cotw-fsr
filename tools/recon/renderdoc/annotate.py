import re, sys
names = {}
for line in open(sys.argv[1]):
    s, k, n = line.rstrip('\n').split('\t')
    names.setdefault(s, []).append(n)
txt = open(sys.argv[2], encoding='utf-8').read()
txt = re.sub(r'\b([0-9a-f]{32})\b', lambda m: '/'.join(names.get(m.group(1), ['?' + m.group(1)[:8]])), txt)
open(sys.argv[3], 'w', encoding='utf-8').write(txt)
