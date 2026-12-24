"""Sound that comes back, on a sound server of its own with no hardware and nothing of the user's; see tests/sound.sh.
    sound.py CBANG late       it plays before there is a server
    sound.py CBANG sink       the speakers are taken away and come back
    sound.py CBANG restart    the server is started again
    sound.py CBANG mic        the microphone is taken away and comes back
with "call-" before it: while it hears a microphone too; with "own-" before all: through cbang's own output instead of SDL's."""
import json, os, pty, re, shutil, signal, struct, subprocess, sys, tempfile, threading, time

cb, what = sys.argv[1], sys.argv[2].split('-')[-1]; call = 'call-' in sys.argv[2]; own = 'own-' in sys.argv[2]
top = tempfile.mkdtemp(prefix='cbang-sound.', dir='/tmp'); run = f'{top}/run'; program = f'{top}/p'
os.mkdir(run, 0o700); os.makedirs(f'{program}/changeable')
env = {k: v for k, v in os.environ.items() if k not in ('DISPLAY', 'WAYLAND_DISPLAY', 'DBUS_SESSION_BUS_ADDRESS', 'PULSE_SERVER', 'PIPEWIRE_REMOTE')}
env.update(XDG_RUNTIME_DIR=run, PIPEWIRE_RUNTIME_DIR=run, XDG_STATE_HOME=top, XDG_CONFIG_HOME=top, CBANG_NO_BACKGROUND_BUILD='1', TERM='xterm')
for k in ('PULSE_RUNTIME_PATH', 'SDL_AUDIODRIVER', 'CBANG_SOUND'): env.pop(k, None)
if not own: env['SDL_AUDIODRIVER'] = 'pipewire'
shutil.copy(os.path.join(os.path.dirname(os.path.realpath(__file__)), 'sound', 'main.cbang'), f'{program}/changeable')
servers = []; mic = None

def start(*args): return subprocess.Popen(args, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
def stop(p): p.kill(); p.wait()
def ask(*args):
    try: return subprocess.run(args, capture_output=True, text=True, env=env, timeout=10).stdout
    except subprocess.TimeoutExpired: return ''
def audio(): return ask(cb, 'audio', program)
def until(f, why):
    end = time.time() + 40
    while not f():
        if time.time() > end: raise SystemExit(f'sound ({sys.argv[2]}): {why}\n{audio()}')
        time.sleep(0.03)

def server():
    servers.append(start('pipewire')); until(lambda: 'core.name' in ask('pw-cli', 'info', '0'), 'the server does not start')
    servers.append(start('wireplumber', '-p', 'policy'))
    if own: servers.append(start('pipewire-pulse')); until(lambda: 'Server Name' in ask('pactl', 'info') if shutil.which('pactl') else os.path.exists(f'{run}/pulse/native'), 'no server for PulseAudio')
def down():
    for p in reversed(servers): stop(p)
    servers.clear()
def sink():
    ask('pw-cli', 'create-node', 'adapter', '{ factory.name=support.null-audio-sink node.name=speakers node.description=Speakers media.class=Audio/Sink object.linger=true audio.position=[FL FR] audio.rate=48000 }')
    until(lambda: '"speakers"' in ask('pw-cli', 'ls', 'Node'), 'no speakers')
def source():
    global mic
    if mic: stop(mic)
    mic = start('pw-cat', '-p', '--target', '0', '-P', '{ node.name=fake node.description="Fake mic" media.class=Audio/Source }', '--raw', '--format', 's16', '--rate', '48000', '--channels', '1', '/dev/zero')

def heard():
    """Does the tone come out of the speakers?"""
    path = f'{top}/heard'
    if os.path.exists(path): os.unlink(path)
    p = start('pw-cat', '-r', '--target', 'speakers', '-P', '{ stream.capture.sink=true }', '--raw', '--format', 'f32', '--rate', '48000', '--channels', '1', path)
    time.sleep(1); p.send_signal(signal.SIGINT)
    try: p.wait(5)
    except subprocess.TimeoutExpired: stop(p)
    b = open(path, 'rb').read() if os.path.exists(path) else b''
    x = struct.unpack(f'<{len(b) // 4}f', b[:len(b) // 4 * 4])[-9600:]
    return len(x) == 9600 and sum(v * v for v in x) / len(x) > 0.01
def samples(): m = re.search(r'(\d+) samples heard', audio()); return int(m[1]) if m else 0
def listens(): n = samples(); time.sleep(0.3); return samples() > n
def lost():
    """How often the program was told that its microphone is gone."""
    return open(f'{program}/binary/terminal.log').read().count('gone')

pid = 0
try:
    if what != 'late':
        server(); sink()
        if call: source()
        time.sleep(1)
    pid, fd = pty.fork()
    if pid == 0: os.execve(cb, [cb, program, '--terminal'] + (['--allow', 'microphone', '--', 'call'] if call else []), env)
    def drain():
        try:
            while os.read(fd, 65536): pass
        except OSError: pass
    threading.Thread(target=drain, daemon=True).start()
    if what == 'late': until(lambda: 'no sound device' in audio(), 'it has a sound device without a server'); server(); sink()
    until(heard, 'nothing is heard')
    if own and what != 'late' and '(PulseAudio)' not in audio() and not subprocess.run(['pkg-config', '--exists', 'libpulse']).returncode: raise SystemExit('sound: not its own output:\n' + audio())
    if own and '(PulseAudio)' in audio():
        name, role = ('Caller', 'Communication') if call else ('p', 'Game')
        props = [o['info']['props'] for o in json.loads(ask('pw-dump')) if (o.get('info') or {}).get('props', {}).get('media.class') == 'Stream/Output/Audio']
        if not any(p.get('application.name') == name and p.get('media.role') == role for p in props): raise SystemExit(f'sound: not known as {name}, {role}: {props}')
    for r in range(0 if what == 'late' else 3):
        if what == 'sink': ask('pw-cli', 'destroy', 'speakers'); time.sleep(0.5 + r * 1.5); sink()
        elif what == 'mic': source()
        else:
            down(); time.sleep(0.2 + r); server(); sink()
            if call: source()
        until(heard, f'not heard again, round {r + 1}')
        if call: until(listens, f'it does not listen again, round {r + 1}')
    if call and what == 'sink' and lost(): raise SystemExit('sound: its microphone went away with the speakers')
finally:
    if pid:
        ask(cb, 'quit', program); time.sleep(0.3)
        try: os.kill(pid, signal.SIGKILL)
        except OSError: pass
    if mic: stop(mic)
    down(); shutil.rmtree(top, ignore_errors=True)
