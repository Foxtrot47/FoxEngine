"""Plays events of an Assetto Corsa FMOD bank offline and returns what they sound like.

Needs the FMOD Studio API for Windows (FMOD_SDK_DIR, default its installer's
location) and Visual Studio: AC's banks use two of the SDK's example plugins,
which are compiled on first use into a cache directory.
"""

import ctypes as C
import os
import re
import subprocess
import tempfile
import wave
from pathlib import Path

import numpy as np

SDK = Path(os.environ.get("FMOD_SDK_DIR", r"C:\Program Files (x86)\FMOD SoundSystem\FMOD Studio API Windows"))
PLUGIN_CACHE = Path(tempfile.gettempdir()) / "fox_fmod_plugins"
PLUGINS = ("fmod_gain", "fmod_distance_filter")
RATE = 48000
BLOCK = 512  # frames per update
OUTPUT_WAVWRITER_NRT = 5
SPEAKERMODE_STEREO = 3
INIT_SYNCHRONOUS_UPDATE = 4
STOP_IMMEDIATE = 1


class Vector(C.Structure):
    _fields_ = [("x", C.c_float), ("y", C.c_float), ("z", C.c_float)]


class Attributes(C.Structure):
    _fields_ = [("position", Vector), ("velocity", Vector), ("forward", Vector), ("up", Vector)]


class Guid(C.Structure):
    _fields_ = [("d1", C.c_uint32), ("d2", C.c_uint16), ("d3", C.c_uint16), ("d4", C.c_uint8 * 8)]


class Parameter(C.Structure):
    _fields_ = [("name", C.c_char_p), ("id", C.c_uint32 * 2), ("minimum", C.c_float), ("maximum", C.c_float),
                ("default", C.c_float), ("type", C.c_int), ("flags", C.c_uint), ("guid", Guid)]


def build_plugins() -> list[Path]:
    built = [PLUGIN_CACHE / f"{name}.dll" for name in PLUGINS]
    if all(path.is_file() for path in built):
        return built
    vswhere = Path(os.environ["ProgramFiles(x86)"]) / "Microsoft Visual Studio/Installer/vswhere.exe"
    root = subprocess.run([vswhere, "-latest", "-prerelease", "-products", "*", "-property", "installationPath"],
                          capture_output=True, text=True, check=True).stdout.strip()
    PLUGIN_CACHE.mkdir(parents=True, exist_ok=True)
    core = SDK / "api" / "core"
    lines = ["@echo off", f'call "{root}\\VC\\Auxiliary\\Build\\vcvars64.bat" >nul']
    lines += [f'cl /nologo /LD /O2 /EHsc /I"{core}\\inc" "{core}\\examples\\plugins\\{name}.cpp" /Fe:{name}.dll'
              for name in PLUGINS]
    script = PLUGIN_CACHE / "build.bat"
    script.write_text("\n".join(lines), encoding="ascii")
    subprocess.run(["cmd", "/c", str(script)], cwd=PLUGIN_CACHE, check=True, stdout=subprocess.DEVNULL)
    return built


def read_guids(path: Path) -> dict[str, Guid]:
    guids = {}
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        match = re.match(r"\{([0-9a-fA-F-]{36})\} (\S.*)", line.strip())
        if match:
            digits = match.group(1).replace("-", "")
            guids[match.group(2).strip()] = Guid(int(digits[:8], 16), int(digits[8:12], 16), int(digits[12:16], 16),
                                                 (C.c_uint8 * 8)(*bytes.fromhex(digits[16:])))
    return guids


class BankPlayer:
    """Renders everything into one WAV; `close` splits it into the takes."""

    def __init__(self, banks: list[Path], guids: Path):
        self.core = core_dll = C.WinDLL(str(SDK / "api/core/lib/x64/fmod.dll"))
        self.studio = C.WinDLL(str(SDK / "api/studio/lib/x64/fmodstudio.dll"))
        self.guids = read_guids(guids)
        self.wav = Path(tempfile.mkdtemp()) / "render.wav"
        self.system = C.c_void_p()
        self._call("System_Create", C.byref(self.system), 0x00020401)
        core = C.c_void_p()
        self._call("System_GetCoreSystem", self.system, C.byref(core))
        core_dll.FMOD_System_SetOutput(core, OUTPUT_WAVWRITER_NRT)
        core_dll.FMOD_System_SetSoftwareFormat(core, RATE, SPEAKERMODE_STEREO, 0)
        core_dll.FMOD_System_SetDSPBufferSize(core, BLOCK, 4)
        self._call("System_Initialize", self.system, 512, INIT_SYNCHRONOUS_UPDATE, 0, C.c_char_p(str(self.wav).encode()))
        for plugin in build_plugins():
            handle = C.c_uint()
            if core_dll.FMOD_System_LoadPlugin(core, str(plugin).encode(), C.byref(handle), 0) != 0:
                raise SystemExit(f"{plugin}: FMOD cannot load it")
        for path in banks:
            bank = C.c_void_p()
            self._call("System_LoadBankFile", self.system, str(path).encode(), 0, C.byref(bank))
        self.master = C.c_void_p()
        core_dll.FMOD_System_GetMasterChannelGroup(core, C.byref(self.master))
        self.takes = []
        self._listener()

    def _call(self, name, *args):
        result = getattr(self.studio, "FMOD_Studio_" + name)(*args)
        if result != 0:
            raise RuntimeError(f"FMOD_Studio_{name}: error {result}")

    def _listener(self):
        at = Attributes(Vector(0, 0, 0), Vector(0, 0, 0), Vector(0, 0, 1), Vector(0, 1, 0))
        self._call("System_SetListenerAttributes", self.system, 0, C.byref(at), None)

    def _update(self):
        self._call("System_Update", self.system)

    def _frames(self) -> int:
        """Frames rendered so far. Loading renders some of its own, so updates do not count them."""
        clock = C.c_ulonglong()
        self.core.FMOD_ChannelGroup_GetDSPClock(self.master, C.byref(clock), None)
        return clock.value

    def description(self, event: str):
        """The event's handle, or None when the bank does not have it."""
        if event not in self.guids:
            return None
        handle = C.c_void_p()
        if self.studio.FMOD_Studio_System_GetEventByID(self.system, C.byref(self.guids[event]), C.byref(handle)) != 0:
            return None
        return handle

    def parameters(self, event: str) -> dict[str, tuple[float, float, float]]:
        handle = self.description(event)
        count = C.c_int()
        self._call("EventDescription_GetParameterDescriptionCount", handle, C.byref(count))
        out = {}
        for i in range(count.value):
            p = Parameter()
            self._call("EventDescription_GetParameterDescriptionByIndex", handle, i, C.byref(p))
            out[p.name.decode("latin-1")] = (p.minimum, p.maximum, p.default)
        return out

    def render(self, event: str, parameters: dict[str, float], seconds: float, settle: float = 0.0,
               position=(0.0, 0.0, 0.5), forward=(0.0, 0.0, -1.0)) -> int:
        """Queues one take of a new instance: `seconds` from `settle` on. Returns its index in close()'s list."""
        handle = self.description(event)
        # Offline rendering does not wait for samples that load in the background.
        self._call("EventDescription_LoadSampleData", handle)
        self._call("System_FlushSampleLoading", self.system)
        instance = C.c_void_p()
        self._call("EventDescription_CreateInstance", handle, C.byref(instance))
        at = Attributes(Vector(*position), Vector(0, 0, 0), Vector(*forward), Vector(0, 1, 0))
        self._call("EventInstance_Set3DAttributes", instance, C.byref(at))
        for name, value in parameters.items():
            self.studio.FMOD_Studio_EventInstance_SetParameterByName(instance, name.encode("latin-1"),
                                                                     C.c_float(value), 1)
        self._call("System_FlushCommands", self.system)
        self._call("EventInstance_Start", instance)
        for _ in range(int(settle * RATE / BLOCK)):
            self._update()
        first = self._frames()
        for _ in range(-int(-seconds * RATE // BLOCK)):
            self._update()
        self.takes.append((first, self._frames()))
        self._call("EventInstance_Stop", instance, STOP_IMMEDIATE)
        self._call("EventInstance_Release", instance)
        for _ in range(8):
            self._update()
        return len(self.takes) - 1

    def close(self) -> list[np.ndarray]:
        """The takes as float stereo arrays, in order."""
        self._call("System_Release", self.system)
        with wave.open(str(self.wav), "rb") as f:
            frames, width = f.getnframes(), f.getsampwidth()
            data = np.frombuffer(f.readframes(frames), dtype=np.int16 if width == 2 else np.float32)
        data = data.reshape(-1, 2).astype(np.float64) / (32768.0 if width == 2 else 1.0)
        self.wav.unlink()
        self.wav.parent.rmdir()
        return [data[a:b] for a, b in self.takes]
