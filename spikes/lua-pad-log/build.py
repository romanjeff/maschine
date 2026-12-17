import pathlib
h=pathlib.Path(__file__).parent; r='Scripts/Maschine/MaschineMH1071/MaschineControllerMH1071.lua'
s=(h/'../../device-export/3.7.3'/r).read_bytes().decode(); m='-- The Instance\n'
assert s.count(m)==1
o=h/'overlay'/r; o.parent.mkdir(parents=True,exist_ok=True)
o.write_bytes(s.replace(m,m+(h/'padlog.lua').read_bytes().decode().replace('\r\n','\n')).encode())
