# Relogio-BT

Firmware só-Bluetooth para o relógio "Smart Weather Clock" modelo **SDC2** (ESP32-C2, tela ST7789 240×240).

- O **Wi-Fi nunca é ligado**. O relógio não acessa internet nem rede nenhuma.
- Conversa só com um computador **pareado com senha** por Bluetooth Low Energy (o relógio mostra 6 dígitos, o PC digita).
- A **hora vem do PC**, junto com mensagens e brilho.
- Rede de segurança do [sdc2-desk-clock](https://github.com/andrewng77/sdc2-desk-clock): contador de travamentos
  (3 → volta ao de fábrica), "alçapão" de tomada (ligar 3 vezes tirando antes de 10 s → volta ao de fábrica),
  período de teste de 10 minutos e comando `voltar-fabrica` pelo Bluetooth.

## Compilar

O GitHub Actions compila a cada push (`.github/workflows/build.yml`, ESP-IDF 5.5.1) e confere tamanho e chip.
O arquivo sai em **Actions → última execução → Artifacts → `SDC2_relogiobt_v0.1`**.

## Instalar

1. Volte o relógio ao firmware de fábrica (do firmware do mascote: `POST /safety/revert`).
2. No painel de fábrica, em **Firmware Update**, envie `SDC2_relogiobt_v0.1.bin` (o nome tem que começar com `SDC2`).
3. O relógio reinicia mostrando **"BT aguardando"** e **"teste 10min"**.
4. Pareie em até 3 minutos: Windows → Configurações → Bluetooth e dispositivos → Adicionar dispositivo → Bluetooth →
   **Relogio-BT** → digite os 6 dígitos que aparecem no relógio.
5. `pip install bleak` e `python pc/relogio.py hora`. Depois de 1 minuto conectado com a hora enviada, o firmware
   fica definitivo; senão volta sozinho ao de fábrica em 10 minutos.

## Usar

```
python pc/relogio.py hora
python pc/relogio.py msg "Reuniao 14h"
python pc/relogio.py brilho 40
python pc/relogio.py ficar
python pc/relogio.py voltar-fabrica
```

## Licença

MIT. Partes derivadas do sdc2-desk-clock (MIT) e fonte font8x8 (domínio público): veja `LICENSE`.
