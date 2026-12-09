"""Ponto de entrada: python -m relogiobt [--bandeja] [--teste]"""
import argparse
import logging
import sys
from logging.handlers import RotatingFileHandler

from . import VERSAO, config, protocolo as P


def _firmware_do_app():
    """O firmware que vem junto com o instalador (firmware/SDC2_relogiobt_*.bin), se houver."""
    pasta = config.recurso("firmware")
    melhor = None
    for arq in sorted(pasta.glob("SDC2_relogiobt_*.bin")) if pasta.exists() else []:
        dados = arq.read_bytes()
        info = P.versao_do_firmware(dados)
        if info and info[0] == "relogiobt" and (melhor is None or P.versao_tupla(info[1]) > P.versao_tupla(melhor[1])):
            melhor = (dados, info[1])
    return melhor


def main():
    ap = argparse.ArgumentParser(prog="Relogio-BT")
    ap.add_argument("--bandeja", action="store_true", help="inicia minimizado na bandeja (usado ao ligar o Windows)")
    ap.add_argument("--teste", action="store_true", help="abre a janela por 2 segundos sem Bluetooth e sai (teste)")
    args = ap.parse_args()

    config.LOGS.mkdir(parents=True, exist_ok=True)
    handlers = [RotatingFileHandler(config.LOGS / "relogio-bt.log", maxBytes=500_000, backupCount=2, encoding="utf-8")]
    if sys.stderr is not None:
        handlers.append(logging.StreamHandler())
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(message)s", handlers=handlers)
    logging.getLogger("bleak").setLevel(logging.WARNING)
    logging.info("Relogio-BT %s iniciando", VERSAO)

    from PySide6.QtCore import QTimer
    from PySide6.QtNetwork import QLocalServer, QLocalSocket
    from PySide6.QtWidgets import QApplication

    app = QApplication(sys.argv)
    app.setApplicationName("Relogio-BT")
    app.setQuitOnLastWindowClosed(False)

    # uma instancia so: se ja estiver aberto, pede para a outra mostrar a janela
    if not args.teste:
        s = QLocalSocket()
        s.connectToServer("Relogio-BT-instancia")
        if s.waitForConnected(300):
            s.write(b"mostrar")
            s.flush()
            s.waitForBytesWritten(300)
            return 0
        servidor = QLocalServer()
        QLocalServer.removeServer("Relogio-BT-instancia")
        servidor.listen("Relogio-BT-instancia")

    from .dispositivo import Dispositivo
    from .janela import Janela

    cfg = config.carregar()
    disp = Dispositivo(cfg)
    janela = Janela(cfg, disp, _firmware_do_app())

    if args.teste:
        janela.show()
        for i in range(janela.menu.count()):
            janela.menu.setCurrentRow(i)
            app.processEvents()
        janela._ao_status({"ver": "0.3", "kept": 0, "teste_ms": 300000, "outro": "x", "dados": 0, "slots": 0})
        janela._ao_estado("conectado")
        QTimer.singleShot(2000, app.quit)
        return app.exec()

    servidor.newConnection.connect(lambda: (servidor.nextPendingConnection(), janela.mostrar()))
    janela.criar_bandeja(app)
    if cfg.get("iniciar_com_windows", True):
        try:
            config.iniciar_com_windows(True)
        except OSError:
            pass
    if not args.bandeja:
        janela.show()
    disp.iniciar()
    return app.exec()


if __name__ == "__main__":
    sys.exit(main())
