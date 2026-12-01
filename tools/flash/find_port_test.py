import sys,types;import os;sys.path.insert(0,os.path.dirname(os.path.abspath(__file__)))
import find_port as F
class P:
    def __init__(s,d,vid=None,pid=None,desc=''):s.device,s.vid,s.pid,s.description=d,vid,pid,desc
fails=0
def ck(c,m):
    global fails
    print(('ok   ' if c else 'FAIL ')+m); fails+=0 if c else 1
nos=lambda *_:None
# one board among bluetooth/other ports
ck(F.pick('esp32s3',lambda:[P('COM3'),P('COM5',0x8087,0x0aaa),P('COM7',0x303A,0x1001)],sleep=nos)=='COM7','single ESP port chosen, others ignored')
# none at first, plugged later
seq=[[],[],[P('COM9',0x1A86,0x7523)]]
st={'i':0}
def lp():
    i=min(st['i'],len(seq)-1);st['i']+=1;return seq[i]
ck(F.pick('esp32',lp,sleep=nos,wait=5)=='COM9','waits for the board to be plugged in')
ck(F.pick('esp32',lambda:[],sleep=nos,wait=1)=='','nothing found -> empty')
# several: chip probe picks
out={'COM4':'Detecting chip type... ESP32\nChip is ESP32-D0WD-V3 (revision v3.1)','COM8':'Detecting chip type... ESP32-S3\nChip is ESP32-S3 (QFN56) (revision v0.2)'}
run=lambda cmd,**k:types.SimpleNamespace(stdout=out.get(cmd[cmd.index('--port')+1],''),stderr='')
two=lambda:[P('COM4',0x1A86,0x7523),P('COM8',0x1A86,0x55D3)]
ck(F.pick('esp32s3',two,run=run,sleep=nos)=='COM8','two boards: S3 picked by chip')
ck(F.pick('esp32',two,run=run,sleep=nos)=='COM4','two boards: plain ESP32 (CYD) picked by chip')
ck(F.pick('esp32p4',two,run=run,sleep=nos,ask=lambda q:'2')=='COM8','no match -> list, user picks 2')
ck(F.chip_matches('ESP32-D0WD-V3 (revision v3.1)','esp32') and not F.chip_matches('ESP32-S3','esp32'),'plain ESP32 rule')
ck(F.chip_matches('ESP32-P4','esp32p4') and F.chip_matches('ESP32-S3 (QFN56)','esp32s3'),'S3/P4 rule')
# re-plug in BOOT mode: new port appears
seq2=[[P('COM7',0x303A,0x1001)],[P('COM7',0x303A,0x1001)],[],[],[P('COM11',0x303A,0x1001)]];st2={'i':0}
def lp2():
    i=min(st2['i'],len(seq2)-1);st2['i']+=1;return seq2[i]
ck(F.pick('esp32s3',lp2,new=True,sleep=nos,wait=5)=='COM11','--new: takes the port that appears')
seq3=[[P('COM7',0x303A,0x1001)]]*3+[[]]*3+[[P('COM7',0x303A,0x1001)]]*9;st3={'i':0}
def lp3():
    i=min(st3['i'],len(seq3)-1);st3['i']+=1;return seq3[i]
ck(F.pick('esp32s3',lp3,new=True,sleep=nos,wait=10)=='COM7' and st3['i']>6,'--new: waits for unplug + replug on the same COM')
st4={'n':0}
def lp4():
    st4['n']+=1;return [P('COM7',0x303A,0x1001)]
ck(F.pick('esp32s3',lp4,new=True,sleep=nos,wait=3)=='COM7' and st4['n']>=6,'--new: never re-plugged -> after timeout uses the only port')
import tempfile,os
import tempfile,os
fake=types.ModuleType('serial');tools=types.ModuleType('serial.tools');lpm=types.ModuleType('serial.tools.list_ports')
lpm.comports=lambda:[P('COM12',0x10C4,0xEA60)];tools.list_ports=lpm;fake.tools=tools
sys.modules.update({'serial':fake,'serial.tools':tools,'serial.tools.list_ports':lpm})
f=os.path.join(tempfile.mkdtemp(),'port.txt')
ck(F.main(['x','esp32',f])==0 and open(f).read()=='COM12','main() writes the port file')
print('ALL PASSED' if not fails else f'{fails} FAILED')
