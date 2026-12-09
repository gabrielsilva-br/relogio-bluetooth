"""
De onde vem o que aparece nas telas novas: musica tocando e notificacoes (APIs do Windows, via winrt) e clima
(Open-Meteo, pela internet do PC; o relogio continua sem rede). Tudo roda no loop asyncio do servico de Bluetooth.
"""
import asyncio
import datetime as dt
import json
import logging
import time
import urllib.parse
import urllib.request

log = logging.getLogger("relogiobt")

# ---------------------------------------------------------------------------------------------------------------- clima

# icones do firmware (ui.h): 0 sol, 1 parcial, 2 nublado, 3 chuva, 4 tempestade, 5 neve, 6 neblina, 7 lua
SOL, PARCIAL, NUBLADO, CHUVA, TEMPESTADE, NEVE, NEBLINA, LUA = range(8)


def wmo(codigo, de_dia=True):
    """Codigo de tempo WMO (Open-Meteo) -> (icone, descricao em portugues)."""
    c = int(codigo)
    if c == 0:
        return (SOL if de_dia else LUA), "Céu limpo"
    if c == 1:
        return (PARCIAL if de_dia else LUA), "Poucas nuvens"
    if c == 2:
        return PARCIAL if de_dia else NUBLADO, "Parcialmente nublado"
    if c == 3:
        return NUBLADO, "Nublado"
    if c in (45, 48):
        return NEBLINA, "Neblina"
    if 51 <= c <= 57:
        return CHUVA, "Garoa"
    if 61 <= c <= 67:
        return CHUVA, "Chuva forte" if c in (65, 67) else "Chuva"
    if 71 <= c <= 77 or c in (85, 86):
        return NEVE, "Neve"
    if 80 <= c <= 82:
        return CHUVA, "Pancadas de chuva"
    if c >= 95:
        return TEMPESTADE, "Tempestade"
    return NUBLADO, "Nublado"


def _get_json(url, timeout=15):
    req = urllib.request.Request(url, headers={"User-Agent": "Relogio-BT"})
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return json.loads(r.read().decode("utf-8"))


def buscar_cidade(nome):
    """Procura a cidade (bloqueante; chame fora da interface). Devolve lista de dicts {nome, lat, lon}."""
    q = urllib.parse.urlencode({"name": nome, "count": 5, "language": "pt", "format": "json"})
    dados = _get_json("https://geocoding-api.open-meteo.com/v1/search?" + q)
    out = []
    for r in dados.get("results") or []:
        partes = [r.get("name"), r.get("admin1"), r.get("country")]
        out.append({"nome": r.get("name", ""), "completo": ", ".join(p for p in partes if p),
                    "lat": r["latitude"], "lon": r["longitude"]})
    return out


def clima_agora(lat, lon):
    """Bloqueante. Devolve dict com temp, tmin, tmax, umidade, icone, descricao."""
    q = urllib.parse.urlencode({
        "latitude": lat, "longitude": lon, "timezone": "auto", "forecast_days": 1,
        "current": "temperature_2m,relative_humidity_2m,weather_code,is_day",
        "daily": "temperature_2m_max,temperature_2m_min",
    })
    d = _get_json("https://api.open-meteo.com/v1/forecast?" + q)
    cur, dia = d["current"], d["daily"]
    icone, desc = wmo(cur["weather_code"], bool(cur.get("is_day", 1)))
    return {"temp": cur["temperature_2m"], "umidade": cur["relative_humidity_2m"], "icone": icone, "descricao": desc,
            "tmin": dia["temperature_2m_min"][0], "tmax": dia["temperature_2m_max"][0]}


# --------------------------------------------------------------------------------------------------------------- musica

def _segundos(v):
    if isinstance(v, dt.timedelta):
        return v.total_seconds()
    try:
        return float(v) / 10_000_000   # TimeSpan em unidades de 100 ns
    except (TypeError, ValueError):
        return 0.0


class Musica:
    """Le a musica do 'controle de midia' do Windows (o mesmo do painel de volume): Spotify, navegador, etc."""

    def __init__(self):
        self.gerente = None
        self.erro = None

    async def ler(self):
        """Devolve dict {tocando, posicao, duracao, titulo, artista} ou None se nada estiver tocando."""
        try:
            if self.gerente is None:
                from winrt.windows.media.control import GlobalSystemMediaTransportControlsSessionManager as G
                self.gerente = await G.request_async()
            s = self.gerente.get_current_session()
            if s is None:
                return None
            props = await s.try_get_media_properties_async()
            if not props or not props.title:
                return None
            tocando = int(s.get_playback_info().playback_status) == 4   # 4 = Playing
            tl = s.get_timeline_properties()
            pos, fim = _segundos(tl.position), _segundos(tl.end_time)
            if tocando and fim > 0:
                try:   # a posicao e a da ultima atualizacao do app: avanca ate agora
                    ultima = tl.last_updated_time
                    if isinstance(ultima, dt.datetime):
                        pos += max(0.0, (dt.datetime.now(dt.timezone.utc) - ultima).total_seconds())
                except Exception:
                    pass
            self.erro = None
            return {"tocando": tocando, "posicao": min(pos, fim) if fim > 0 else 0, "duracao": fim,
                    "titulo": props.title, "artista": props.artist or props.album_artist or ""}
        except Exception as e:
            if self.erro != str(e):
                log.info("musica indisponivel: %s", e)
            self.erro = str(e)
            self.gerente = None
            return None


# --------------------------------------------------------------------------------------------------------- notificacoes

class Notificacoes:
    """
    Le as notificacoes do Windows (Central de Notificacoes). O Windows pede permissao uma vez ("Permitir que o
    Relogio BT acesse suas notificacoes"). Conferimos a lista a cada poucos segundos e mandamos so as novas.
    """

    def __init__(self):
        self.ouvinte = None
        self.vistas = set()
        self.primeira = True
        self.situacao = "desligado"   # desligado | ok | negado | indisponivel

    async def preparar(self):
        try:
            from winrt.windows.ui.notifications.management import UserNotificationListener
            ouvinte = UserNotificationListener.current
            acesso = int(await ouvinte.request_access_async())   # 1 = Allowed, 2 = Denied
            if acesso != 1:
                self.situacao = "negado"
                return False
            self.ouvinte = ouvinte
            self.situacao = "ok"
            return True
        except Exception as e:
            log.info("notificacoes indisponiveis: %s", e)
            self.situacao = "indisponivel"
            return False

    async def novas(self):
        """Lista de (app, titulo, corpo) que chegaram desde a ultima chamada (na primeira, nenhuma: so marca as atuais)."""
        if self.ouvinte is None:
            return []
        from winrt.windows.ui.notifications import KnownNotificationBindings, NotificationKinds
        try:
            lista = await self.ouvinte.get_notifications_async(NotificationKinds.TOAST)
        except Exception as e:
            log.info("falha lendo notificacoes: %s", e)
            return []
        out, atuais = [], set()
        for n in lista:
            atuais.add(n.id)
            if n.id in self.vistas or self.primeira:
                continue
            try:
                app = n.app_info.display_info.display_name if n.app_info else ""
            except Exception:
                app = ""
            textos = []
            try:
                b = n.notification.visual.get_binding(KnownNotificationBindings.toast_generic)
                if b is not None:
                    textos = [t.text for t in b.get_text_elements() if t.text]
            except Exception:
                pass
            if not textos and not app:
                continue
            titulo = textos[0] if textos else app
            out.append((app, titulo, " ".join(textos[1:])))
        self.vistas = atuais
        self.primeira = False
        return out


class Temporizador:
    """Ajuda a rodar coisas de tempos em tempos dentro do loop da sessao."""

    def __init__(self, segundos):
        self.segundos = segundos
        self.ultimo = 0.0

    def hora(self, forcar=False):
        agora = time.monotonic()
        if forcar or agora - self.ultimo >= self.segundos:
            self.ultimo = agora
            return True
        return False


async def em_thread(func, *args):
    return await asyncio.get_running_loop().run_in_executor(None, func, *args)
