"""Configuracao do app (fica no PC: o relogio nao guarda tudo, entao o app reenvia ao conectar)."""
import copy
import json
import os
import sys
import uuid
from pathlib import Path

PASTA = Path(os.environ.get("APPDATA", Path.home() / ".config")) / "Relogio-BT"
ARQUIVO = PASTA / "config.json"
BIBLIOTECA = PASTA / "animacoes"
LOGS = PASTA / "logs"

PADRAO = {
    "brilho": 60,
    "rotacao": 8,
    "telas": {"relogio": True, "animacao": True, "cartoes": True, "mensagem": True,
              "musica": True, "clima": True, "notificacoes": True},
    "clima": {"cidade": "", "completo": "", "lat": None, "lon": None},
    "notif_privado": False,    # True: no relogio aparece so o nome do app, sem o conteudo
    "cartao_notebook": True,
    "mensagem": "",
    "cartoes": [
        {"titulo": "", "linhas": [{"rotulo": "", "valor": "", "pct": None} for _ in range(4)]} for _ in range(3)
    ],
    "animacao": "m1",          # "off", "m1".."m5" (Bit) ou "u:<id>" (da biblioteca)
    "biblioteca": [],          # {"id", "nome", "slot"}
    "iniciar_com_windows": True,
}

# (codigo no relogio, nome, arquivo de previa em recursos/mascote) - mesma ordem de tools/gen_mascote.py
MASCOTES = [("m1", "Bit piscando", "piscar"), ("m2", "Bit acenando", "acenar"), ("m3", "Bit dormindo", "dormir"),
            ("m4", "Bit pulando", "pular"), ("m5", "Bit feliz", "feliz")]


def _mesclar(base, novo):
    for k, v in novo.items():
        if k in base and isinstance(base[k], dict) and isinstance(v, dict):
            _mesclar(base[k], v)
        else:
            base[k] = v
    return base


def carregar():
    cfg = copy.deepcopy(PADRAO)
    try:
        if ARQUIVO.exists():
            _mesclar(cfg, json.loads(ARQUIVO.read_text(encoding="utf-8")))
    except Exception:
        pass   # arquivo quebrado: comeca do padrao
    while len(cfg["cartoes"]) < 3:
        cfg["cartoes"].append(copy.deepcopy(PADRAO["cartoes"][0]))
    for c in cfg["cartoes"]:
        while len(c["linhas"]) < 4:
            c["linhas"].append({"rotulo": "", "valor": "", "pct": None})
    return cfg


def salvar(cfg):
    PASTA.mkdir(parents=True, exist_ok=True)
    tmp = ARQUIVO.with_suffix(".tmp")
    tmp.write_text(json.dumps(cfg, ensure_ascii=False, indent=2), encoding="utf-8")
    tmp.replace(ARQUIVO)


def novo_id():
    return uuid.uuid4().hex[:10]


def arquivos_da_animacao(anim_id):
    BIBLIOTECA.mkdir(parents=True, exist_ok=True)
    return {
        "pequena": BIBLIOTECA / f"{anim_id}.ram.ra1",     # cabe na RAM do relogio (40 KB)
        "grande": BIBLIOTECA / f"{anim_id}.slot.ra1",     # para gravar no relogio (ate 256 KB)
        "previa": BIBLIOTECA / f"{anim_id}.gif",
    }


def recurso(nome):
    """Arquivo empacotado junto com o app (PyInstaller) ou na pasta do codigo."""
    base = Path(getattr(sys, "_MEIPASS", Path(__file__).resolve().parent.parent))
    return base / nome


# ---- iniciar com o Windows (chave Run do usuario) ----

_RUN = r"Software\Microsoft\Windows\CurrentVersion\Run"


def comando_inicio():
    if getattr(sys, "frozen", False):
        return f'"{sys.executable}" --bandeja'
    pythonw = Path(sys.executable).with_name("pythonw.exe")
    return f'"{pythonw}" -m relogiobt --bandeja'


def iniciar_com_windows(ligar):
    if sys.platform != "win32":
        return
    import winreg
    with winreg.OpenKey(winreg.HKEY_CURRENT_USER, _RUN, 0, winreg.KEY_SET_VALUE) as k:
        if ligar:
            winreg.SetValueEx(k, "Relogio-BT", 0, winreg.REG_SZ, comando_inicio())
        else:
            try:
                winreg.DeleteValue(k, "Relogio-BT")
            except FileNotFoundError:
                pass
