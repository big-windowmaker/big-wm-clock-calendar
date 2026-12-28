# Changelog

## Não lançada

- **Novo evento** e **Editar evento** rolam o formulário quando falta altura
  (tela pequena ou teclado virtual acoplado): Salvar e Cancelar, e o aviso do
  que está errado, ficam sempre à vista. O Tab sai das notas para os botões.

## 0.3.1

- O ladrilho não mostra mais o fundo preto na prévia da Central de DockApps:
  ali o Xwayland roda sem compositor, e a janela recorta a própria forma, como
  no Window Maker.

## 0.3.0

- **Adicionar conta › Microsoft…**: os calendários do Outlook.com e do
  Microsoft 365 (contas pessoais, de trabalho e de escola) chegam pelo
  Microsoft Graph, somente leitura, de um ano para trás até dois anos à
  frente. O login abre no navegador (OAuth 2.0 com PKCE) e o chaveiro guarda
  só o token de renovação. Depende do ID de um app do Microsoft Entra
  informado na compilação (docs/microsoft-oauth.md).
- No estilo monocromático, os dígitos do relógio têm o traço mais grosso,
  para ler melhor o escuro sobre o LCD claro.
- No wlmaker, tirar o ladrilho do Dock encerra o programa, e ele abre de
  novo pelo menu de aplicativos: o ladrilho publica o seu PID
  (`_NET_WM_PID`).
- O menu do botão direito só oferece **Opções do Window Maker…** no Window
  Maker, onde abre o menu do ícone; no wlmaker, esse menu fica na borda do
  ladrilho.

## 0.2.0

- Novo visual em pixel art: o LCD e a folha de calendário do wmclock,
  com os dígitos dele, e placas de papel, nos estilos LCD ciano, LED
  vermelho e monocromático (item **Estilo** do menu). Entre as peças
  aparece o próprio ladrilho do Dock, sem moldura desenhada. O tema
  claro/escuro do big-wm não muda mais o ladrilho.
- Sinais ao lado do relógio: lembrete tocado, evento em andamento, nascer e
  pôr do sol e noite, com os horários do sol calculados pela cidade do fuso.
- O layout Agenda mostra o próximo evento até um ano adiante, com quanto
  falta em dias, horas e minutos.
- O layout Calendário e agenda mostra o total de eventos do dia.
- **Mostrar segundos** virou **Piscar os segundos**: os dois-pontos piscam
  e os dígitos ficam grandes.
- **Adicionar conta** oferece Nextcloud, iCloud e outro servidor CalDAV,
  cada um com o que pedir e onde criar a senha de app. A busca acha os
  calendários do iCloud no servidor que a Apple indica e os do Nextcloud
  instalado num subdiretório; senha recusada aparece como tal. Guia em
  docs/contas.md.
- **Adicionar conta › Google…**: o login abre no navegador (OAuth 2.0 com
  PKCE) e os calendários sincronizam pelo CalDAV do Google; o chaveiro
  guarda só o token de renovação. Depende de json-glib e de um cliente OAuth
  informado na compilação (docs/google-oauth.md).
- As janelas de aviso e de pergunta têm título.
- A sincronização roda de novo ao voltar da suspensão e quando a rede
  volta; depois de uma falha, tenta de novo em 5, 15 e 60 minutos.
- Quando o servidor substitui alterações feitas aqui, a conta mostra
  **Revisar alterações…**: cada evento aparece com a versão feita aqui ao
  lado da atual, para manter a do servidor ou usar a sua, que volta ao
  servidor na sincronização seguinte. As alterações ficam em
  `~/.local/state/big-wm-clock-calendar/conflicts/<calendário>/`; as
  guardadas pela 0.1 passam para lá na primeira sincronização.
- No wlmaker, as janelas Novo evento e Calendários e contas abrem com
  moldura e título e aceitam o teclado; um calendário novo recebe o nome
  digitado logo depois de criado.
- A agenda do ponteiro parado tem botão de fechar e, no X11, depois de um
  clique nela, fecha também quando o ponteiro fica 10 segundos longe dela.

## 0.1.1

- O menu do ladrilho fecha a agenda que estava aberta: com o clique direito
  sobre o ladrilho, ela ficava embaixo do menu.
- Na sessão Wayland, a agenda fecha quando o ponteiro sai do ladrilho ou
  dela, também depois de um clique nela; antes ficava aberta até um clique
  fora ou o Esc.

## 0.1.0

- Primeira versão: o dock-app de 64 px com cinco layouts (relógio, dia,
  agenda, completo e calendário), agenda ao parar o ponteiro, lembretes
  pelas notificações e menu no Window Maker e no wlmaker.
- Calendário com as vistas Dia, Semana, Mês, Ano e Agenda, eventos com
  repetição (RFC 5545) e lembretes, importação e exportação iCalendar.
- Calendários locais, assinaturas ICS/WebCal e contas CalDAV com
  sincronização nos dois sentidos; senhas e endereços no chaveiro.
- Traduções em 29 idiomas (po/LINGUAS).
