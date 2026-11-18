"""Generate a small sparse LP fixture for recovery conversion checks."""
from pathlib import Path
import struct
from dsu_super_tests import fixture
root=Path(__file__).resolve().parents[1]/'out'
raw=root/'sparse-probe-raw.img'; fixture(raw)
data=raw.read_bytes(); blocks=len(data)//4096
header=struct.pack('<IHHHHIIII',0xed26ff3a,1,0,28,12,4096,blocks,1,0)
chunk=struct.pack('<HHII',0xcac1,0,blocks,12+len(data))
(root/'sparse-probe.img').write_bytes(header+chunk+data)
(root/'sparse-probe-bad.img').write_bytes(header+chunk+data[:128])
