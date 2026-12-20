"""Record raw interleaved S3 chess trials from the admitted temporary benchmark."""
import argparse
import collections
import json
import os
import re
import time
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))
from tools.dev.devices import normalize_usb_serial
from tools.dev.rom_flash import inspect_firmware_image
from tools.elo.capture_s3_panel import open_console, query

def require(condition, message):
    if not condition:
        raise ValueError(message)

INTS = {
    'ok','case','limit','tt','clock','elapsed_us','cycles','nodes','depth','score',
    'guard','stack_sample','task_hwm','heap_before','heap_after','core','mhz',
}
CLOCKS = (4,0,1,0,0,1,0,0,0,0,99,4)


def fields(row):
    return dict(re.findall(r'(\w+)=([^\s]+)', row))


def check_status(link, elf_sha, device, nonce=None, image_sha=None):
    rows = [r for r in query(link, 'bench status') if r.startswith('BENCH status ')]
    require(len(rows) == 1, 'missing unique live benchmark status line')
    status = fields(rows[0])
    expect = dict(app='litch-rust-cpp-s3-v1', elf=elf_sha[:16],
                  usb='303a:4001', mhz='240', worker_core='0', worker_stack='65536',
                  worker='1',busy='0',storage_attempts='0',opt='engine-o3')
    require(all(status.get(k) == v for k,v in expect.items()),
            'benchmark did not meet physical/worker/storage identity constraints: '+str(status))
    require(normalize_usb_serial(status.get('serial','')) == device, 'unexpected live device serial')
    if 'image_sha256' in status:
        require(status['image_sha256'] == image_sha, 'unexpected live runtime image')
    require(re.fullmatch(r'[0-9a-f]{8}', status['nonce']) and
            (nonce is None or nonce == status['nonce']), 'benchmark boot identity changed')
    return status


def typed_result(line):
    values = fields(line)
    require(INTS <= values.keys(), 'a required measurement field is absent')
    values.update({k:int(values[k]) for k in INTS})
    require(values['ok']==1 and values['core']==0 and values['mhz']==240 and
            values['elapsed_us']>0 and values['cycles']>0 and values['task_hwm']>0 and
            min(values['heap_before'],values['heap_after'])>0, 'measured result, CPU, or heap mismatch')
    require(1 <= values['case'] <= len(CLOCKS) and CLOCKS[values['case'] - 1] == values['clock'],
            'reported root or reversible move clock differs')
    if values['work'] in ('nodes','ms','depth'):
        forced = (values['arm'].startswith('rust-') and (values['case'], values['move']) in ((4, 'a8b8'), (9, 'e4d3')) and
                  values['nodes'] == 0 and values['depth'] == 0)
        require(re.fullmatch('[a-h][1-8][a-h][1-8][qrbn]?|0000',values['move']) and
                (values['nodes']>0 or forced), 'invalid legal-search evidence')
    return values


def capture(link, command, status, out, max_seconds):
    start = time.monotonic()
    results = []
    sent = command.encode() + b'\n'
    link.reset_input_buffer()
    require(link.write(sent)==len(sent), 'partial serial request')
    append(out, 'command', command)
    buffered = bytearray()
    accepted = False
    while time.monotonic()-start < max_seconds:
        eol = buffered.find(b'\n')
        if eol < 0:
            buffered.extend(link.read(max(1, min(4096,link.in_waiting))))
            require(len(buffered)<8192,'unterminated benchmark stream')
            continue
        line = buffered[:eol]
        del buffered[:eol+1]
        s = line.decode('ascii', errors='replace').strip()
        if not s:
            continue
        append(out, 'serial', s)
        if s.startswith('BENCH accepted '):
            require(fields(s).get('nonce')==status['nonce'] and not accepted,
                    'ambiguous benchmark admission')
            accepted = True
        if s.startswith('BENCH result '):
            require(accepted,'unbound benchmark result')
            row = typed_result(s)
            results.append(row)
            append(out, 'result', row)
            n = len(results)
            if n==1 or n%15==0:
                print(command, n, 'rows', round(time.monotonic()-start,1),'seconds',flush=True)
        if s.startswith('BENCH done '):
            done = fields(s)
            require(accepted and done.get('ok')=='1' and done.get('nonce')==status['nonce'] and
                    done.get('storage_attempts')=='0',
                    'failed benchmark command or unexplained boot change: '+s)
            print(command, 'finished',len(results),'rows in',round(time.monotonic()-start,2),'seconds',flush=True)
            return results
        if s.startswith(('BENCH error ', 'BENCH rejected ', 'BENCH failure ', 'Guru Meditation', 'abort() was called', 'Rebooting...')):
            raise RuntimeError('physical benchmark failed: '+s)
    raise TimeoutError('measurement did not complete in time: '+command)


def append(out, event, value):
    out.write(json.dumps(dict(wall_ns=time.time_ns(),event=event,value=value))+'\n')
    out.flush()


def verify_suite(rows, phase, rounds, nodes, millis, depth):
    require(len(rows)==92*rounds, 'incomplete suite: expected 92 rows per repetition')
    for i in range(rounds):
        current = rows[92*i:92*(i+1)]
        seen = collections.Counter((r['case'],r['work'],r['arm']) for r in current)
        plain = ('rust-'+phase, 'cpp-raw-'+phase)
        arms = plain+('cpp-product-'+phase,)
        for root in range(1,7):
            for op in ('refresh','forward','update'):
                for arm in plain:
                    require(seen[(root,op,arm)]==1, 'missing paired arithmetic sample')
                checks = {r['checksum'] for r in current if r['case']==root and r['work']==op}
                require(len(checks)==1, 'Rust/C++ numerical checksum differs')
            for op in ('nodes','ms','depth'):
                for arm in arms:
                    require(seen[(root,op,arm)]==1, 'missing matched search sample')
        for r in current:
            limit = {'nodes':nodes,'ms':millis,'depth':depth}.get(r['work'])
            require(r['tt']==320 and (limit is None or r['limit']==limit),
                    'unmatched suite limit or TT')
        control = [r for r in current if r['work']=='row']
        require(len(control)==2 and len({r['checksum'] for r in control})==1,
                'signed row/dot language controls differ')


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('kind',choices=('suite','extra','tt','micro','micro-holdout','micro-search','fresh-search','smoke'))
    p.add_argument('phase',choices=('scalar','pie'))
    p.add_argument('--rounds',type=int,choices=range(1,6),default=1)
    p.add_argument('--nodes',type=int,default=8192)
    p.add_argument('--ms',type=int,default=1000)
    p.add_argument('--depth',type=int,default=4)
    p.add_argument('--port', required=True)
    p.add_argument('--device', required=True)
    p.add_argument('--firmware', type=Path, required=True)
    p.add_argument('--output', type=Path, required=True)
    a=p.parse_args()
    serial = normalize_usb_serial(a.device)
    image = inspect_firmware_image(a.firmware)
    require(image.chip_id == 9, 'an ESP32-S3 image is required')
    binary = a.firmware.read_bytes()
    require(len(binary) >= 0xd0, 'missing embedded ELF digest')
    elf = binary[0xb0:0xd0].hex()
    require(elf != '0'*64, 'missing embedded ELF digest')
    output = a.output
    if output.exists():
        raise FileExistsError(output)
    with open_console(a.port, serial) as link, output.open('x') as out:
        state=check_status(link,elf,serial,image_sha=image.image_sha256)
        append(out,'bound',dict(image_sha256=image.image_sha256, file_sha256=image.sha256,
                                elf=elf, status=state, command={k:str(v) if isinstance(v,Path) else v for k,v in vars(a).items()}))
        if state['phase']=='scalar' and a.phase=='pie':
            capture(link,'bench enable-pie',state,out,20)
            state=check_status(link,elf,serial,state['nonce'],image.image_sha256)
        require(state['phase']==a.phase, 'requested kernel phase is not the current phase')
        if a.kind=='suite':
            command=f'bench suite {a.phase} {a.rounds} {a.nodes} {a.ms} {a.depth}'
            rows=capture(link,command,state,out,3000)
            verify_suite(rows,a.phase,a.rounds,a.nodes,a.ms,a.depth)
        elif a.kind=='smoke':
            records=[]
            for arm in ('rust-'+a.phase,'cpp-raw-'+a.phase):
                r=capture(link,f'bench run {arm} 1 forward 16 320',state,out,30)
                require(len(r)==1 and r[0]['arm']==arm and r[0]['work']=='forward' and
                        r[0]['limit']==16 and r[0]['case']==1,'incorrect forward control')
                records.extend(r)
            require(records[0]['checksum']==records[1]['checksum'],'forward arithmetic control mismatch')
        elif a.kind=='fresh-search':
            for root in range(1,7):
                arms=['rust-'+a.phase,'cpp-raw-'+a.phase]
                if root%2==0: arms.reverse()
                for arm in arms:
                    r=capture(link,f'bench isolated {arm} {root} nodes {a.nodes} 320',state,out,90)
                    require(len(r)==1 and (r[0]['arm'],r[0]['case'],r[0]['work'],r[0]['limit'],r[0]['tt']) ==
                            (arm,root,'nodes',a.nodes,320), 'mismatched fresh-task search')
        elif a.kind=='micro-search':
            for rep in range(7):
                for root,work,reps in [(1,'row',4096)] + [(case,'search-forward',256) for case in range(1,7)]:
                    arms=['rust-'+a.phase,'cpp-raw-'+a.phase]
                    if (root+rep)%2==0: arms.reverse()
                    checks=[]
                    for arm in arms:
                        r=capture(link,f'bench run {arm} {root} {work} {reps} 320',state,out,90)
                        require(len(r)==1 and (r[0]['arm'],r[0]['case'],r[0]['work'],r[0]['limit'],r[0]['tt']) ==
                                (arm,root,work,reps,320), 'mismatched search evaluator trial')
                        checks.append(r[0]['checksum'])
                    require(checks[0]==checks[1], 'search evaluator numerical mismatch')
        elif a.kind in ('micro','micro-holdout'):
            roots=(1,2,6) if a.kind=='micro' else (3,4,5)
            for rep in range(7):
                for root,work,reps in [(1,'row',4096)]+[
                        (case,op,256) for case in roots for op in ('refresh','forward','update')]:
                    arms=['rust-'+a.phase,'cpp-raw-'+a.phase]
                    if (root+rep)%2==0:
                        arms.reverse()
                    checks=[]
                    for arm in arms:
                        r=capture(link,f'bench run {arm} {root} {work} {reps} 320',state,out,90)
                        require(len(r)==1 and (r[0]['arm'],r[0]['case'],r[0]['work'],r[0]['limit'])==
                                (arm,root,work,reps),'unmatched interleaved arithmetic trial')
                        checks.append(r[0]['checksum'])
                    require(checks[0]==checks[1],'numerical mismatch in alternating arithmetic sample')
        elif a.kind=='tt':
            for rep in range(a.rounds):
                for root in (1,2,6):
                    for tt in ((320,426,1365) if rep % 2 == 0 else (1365,426,320)):
                        arm='rust-'+a.phase
                        r=capture(link,f'bench run {arm} {root} nodes {a.nodes} {tt}',state,out,200)
                        require(len(r)==1 and (r[0]['case'],r[0]['arm'],r[0]['tt'],r[0]['limit'])==
                                (root,arm,tt,a.nodes), 'mismatched original TT trial')
        else:
            for rep in range(a.rounds):
                for root in range(7,13):
                    arms=('rust-'+a.phase,'cpp-raw-'+a.phase,'cpp-product-'+a.phase)
                    if (root+rep)%2==0:
                        arms=tuple(reversed(arms))
                    for op,limit in [('nodes',a.nodes),('ms',a.ms),('depth',a.depth)]:
                        for arm in arms:
                            r=capture(link,f'bench run {arm} {root} {op} {limit} 320',state,out,200)
                            require(len(r)==1 and (r[0]['case'],r[0]['arm'],r[0]['work'],r[0]['tt'],r[0]['limit'])==
                                    (root,arm,op,320,limit), 'mismatched diverse root')
        final=check_status(link,elf,serial,state['nonce'],image.image_sha256)
        require(final['phase']==a.phase,'evaluation kernel mode changed during capture')
        append(out,'completed',final)
        os.fsync(out.fileno())
    print('validated physical receipt',output,flush=True)


if __name__=='__main__':
    main()
