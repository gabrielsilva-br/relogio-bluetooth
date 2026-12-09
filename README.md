# Relógio BT

Transforma o relógio "Smart Weather Clock" modelo **SDC2** (ESP32-C2, tela 240×240) num aparelho só-Bluetooth,
configurado por um app no Windows.

**Como é para usar:** ligue o relógio na tomada, instale o app, pareie pelo app e configure tudo pela janela.

## O que tem

- **Firmware** (`firmware/`): Wi-Fi sempre desligado; Bluetooth Low Energy com pareamento por código de 6 dígitos;
  telas que alternam (relógio, clima, música tocando, animação, cartões com barras, mensagem) e notificações do
  Windows por cima, por 10 segundos; fonte Inter com acentos; mascote original
  **Bit** com 5 animações; animações suas enviadas pelo app; atualização do próprio firmware pelo Bluetooth.
- **App do Windows** (`app/`): ícone na bandeja, janela com as abas Dispositivo, Telas, Cartões, Animações e Sobre;
  pareamento pelo app; importação de GIF (converte e reduz sozinho); inicia com o Windows; instalador `.exe`.
  O app lê a música do controle de mídia do Windows, as notificações da Central de Notificações (com permissão do
  Windows e opção de privacidade) e o clima pela internet do PC (Open-Meteo, sem chave); o relógio só recebe o texto.

## Segurança do aparelho

Rede de segurança herdada do [sdc2-desk-clock](https://github.com/andrewng77/sdc2-desk-clock) (MIT):

- 3 travamentos seguidos → volta para o outro programa guardado;
- ligar 3 vezes tirando da tomada antes de 10 s → volta para o outro programa;
- todo firmware novo entra em **teste de 10 minutos** e só fica se o app conectar, mandar a hora e ele rodar 1 minuto.

O relógio guarda dois programas. No começo, o outro é o **firmware de fábrica**. Pelo app dá para **substituir o
firmware de fábrica** (fica uma cópia deste no lugar): isso libera a área de dados para **gravar animações** (8
posições de 256 KB que sobrevivem a falta de energia) e faz toda atualização ter a versão anterior de reserva. Depois
disso, voltar ao firmware de fábrica só abrindo o aparelho e gravando o backup completo pela serial.

## Compilar

O GitHub Actions faz tudo (`.github/workflows/build.yml`):

1. testa o desenho das telas no PC e compila o firmware (ESP-IDF 5.5.1) → artifact **firmware**;
2. testa o app, abre a janela sem tela, empacota (PyInstaller) e gera o instalador (Inno Setup)
   → artifact **Relogio-BT-Instalador**. O instalador já leva o firmware dentro, para atualizar o relógio pelo app.

## Pastas

| Pasta | Conteúdo |
|---|---|
| `firmware/main/main.c` | segurança, Bluetooth, envio de animações, atualização, armazenamento |
| `firmware/main/ui.c` | desenho das telas (C puro, testado no PC por `tools/preview.c`) |
| `app/relogiobt/` | app: `janela.py` (interface), `dispositivo.py` (Bluetooth), `protocolo.py`, `animacao.py` |
| `tools/` | `gen_fonts.py` (fonte Inter → `fonts.h`), `gen_mascote.py` (Bit → `mascote.h`), `preview.c` |

## Licença

MIT. Partes do sdc2-desk-clock (MIT); fonte Inter (SIL OFL 1.1, `firmware/main/fonts-OFL.txt`). O mascote Bit é
criação original deste projeto.
