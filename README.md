# Relógio e Calendário (big-wm-clock-calendar)

Hora, data e próximo compromisso num ladrilho do Dock do Window Maker, com um calendário completo a um clique.

![Os cinco layouts do dock-app: relógio, dia, agenda, completo e calendário, com o compromisso Reunião em 28 minutos](docs/screenshots/layouts.png)

- Veja a hora, a data e o próximo compromisso sem abrir nada; escolha entre cinco layouts.
- Pare o ponteiro sobre o ladrilho para ver o mês e o que falta hoje.
- Receba lembretes pelas notificações da sessão.
- Use calendários locais, assine calendários ICS/WebCal e sincronize contas CalDAV.
- Senhas e endereços de assinatura ficam no chaveiro, nunca em arquivo de texto.

Parte do [Big WindowMaker](https://github.com/big-windowmaker).

## Install

Ainda não está no repositório `[big-wm]`: compile o pacote com o [PKGBUILD](pkgbuild/PKGBUILD) e instale-o.

```sh
cd pkgbuild
CLOCK_CALENDAR_SOURCE="git+file://$PWD/.." makepkg -si
```

## Use

Rode `big-wm-clock-calendar` numa sessão Window Maker, arraste o ícone para o Dock e marque-o para iniciar com a sessão.

| No ladrilho | Faz |
|---|---|
| Clique esquerdo, roda do mouse | Troca o layout (o escolhido é lembrado) |
| Botão do meio | Abre o calendário |
| Botão direito | Menu: abrir o calendário, novo evento, layout, relógio de 24 horas, segundos, modo discreto |
| Ponteiro parado | Mês e agenda do dia |

![Agenda ao parar o ponteiro sobre o ladrilho: o mês e os três compromissos de hoje](docs/screenshots/popup.png)

O calendário (`big-wm-calendar`) tem as vistas Dia, Semana, Mês, Ano e Agenda (Ctrl+1 a Ctrl+5), novo evento com Ctrl+N, hoje com Ctrl+T, e importa e exporta arquivos iCalendar. Eventos podem se repetir (todo dia, dia útil, semana, mês, ano), com fim por data ou número de vezes, e ter lembrete.

![Calendário na vista Semana, com o dia de hoje marcado e um compromisso à noite](docs/screenshots/calendar.png)

### Calendários e contas

No menu do calendário, **Calendários e contas…**:

- **Novo calendário**: fica só neste computador.
- **Assinar…**: um endereço `https://`, `webcal://` ou `webcals://`; somente leitura, baixado de novo a cada hora.
- **Adicionar conta CalDAV…**: servidor, usuário e senha; o programa procura os calendários da conta e você escolhe quais adicionar. Mudanças feitas aqui e no servidor vão para os dois lados.

Quando o mesmo evento muda aqui e no servidor, vale a versão do servidor e a sua fica guardada em `~/.local/state/big-wm-clock-calendar/conflicts/`; a mensagem de estado da conta diz o arquivo. Excluir um calendário manda os eventos para a lixeira.

A sincronização roda pelo dock-app (um minuto depois de entrar na sessão, depois no intervalo da assinatura ou conta, e uma vez cinco minutos depois de uma falha) e ao abrir o calendário; `big-wm-calendar-sync` também roda à mão.

### Arquivos

| Caminho | Guarda |
|---|---|
| `~/.config/big-wm/clock-calendar.conf` | Layout e opções do dock-app |
| `~/.config/big-wm/calendars.conf` | Nome, cor, tipo e servidor de cada calendário |
| `~/.local/share/big-wm-clock-calendar/calendars/` | Um arquivo `.ics` por calendário |
| `~/.local/state/big-wm-clock-calendar/sync/` | Estado da sincronização e conflitos |

## Help

Problemas e sugestões: [issues do projeto](https://github.com/big-windowmaker/big-wm-clock-calendar/issues).

## Contributing

Compilar e testar (precisa de meson, gtk3, libical, libsoup3 e libsecret):

```sh
meson setup build
meson test -C build
```

Mudanças vão por pull request ao `main`; o CI compila, testa e empacota.

## License

GPL-2.0-or-later, ver [LICENSE](LICENSE).
