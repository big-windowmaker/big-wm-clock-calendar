# Conectar contas de calendário

As contas ficam em **Calendários e contas…**, no menu do calendário, botão
**Adicionar conta**. O programa procura os calendários de eventos da conta e
você escolhe quais adicionar; depois disso, uma mudança feita aqui ou no
servidor chega aos dois lados.

## Google

1. No calendário, **Adicionar conta › Google…** e **Entrar com o Google**.
2. A página de login do Google abre no navegador. Entre na conta e permita o
   acesso aos calendários; a página diz quando o login terminou.
3. De volta ao calendário, marque os calendários que quer e **Adicionar**.

A senha do Google fica só no navegador: o chaveiro guarda a permissão que o
Google dá ao programa (um token de renovação), e as mudanças vão pelo CalDAV
do Google. A opção só aparece quando o pacote foi compilado com o cliente
OAuth do projeto ([docs/google-oauth.md](google-oauth.md)).

Para cortar o acesso, remova o programa em
[Conta do Google › Apps e serviços de terceiros](https://myaccount.google.com/connections).

## Nextcloud

1. No Nextcloud, abra **Configurações › Segurança › Dispositivos & sessões**
   e crie uma senha de app com um nome que você reconheça depois, como
   "Relógio e Calendário".
2. No calendário, **Adicionar conta › Nextcloud…**.
3. Em **Servidor**, o endereço que você abre no navegador, como
   `https://cloud.example.com` ou `https://example.com/nextcloud`. Em
   **Usuário**, o seu nome de login; em **Senha de app**, a senha do passo 1.
4. **Procurar calendários**, marque os que quer e **Adicionar**.

O programa acha os calendários pelo endereço digitado, pelo
`/.well-known/caldav` do servidor ou, numa instalação em subdiretório, por
`remote.php/dav` sob o endereço digitado. O ownCloud funciona do mesmo jeito.

Para cortar o acesso, apague a senha de app na mesma página do Nextcloud.

## iCloud

A conta Apple precisa da autenticação de dois fatores, que a Apple exige
para gerar senhas específicas de apps.

1. Em [account.apple.com](https://account.apple.com), abra
   **Início de sessão e segurança › Senhas específicas de apps** e gere uma
   senha ([instruções da Apple](https://support.apple.com/pt-br/102654)).
2. No calendário, **Adicionar conta › iCloud…**.
3. Em **Conta Apple**, o e-mail da conta; em **Senha específica do app**, a
   senha do passo 1. Nunca a senha principal da Conta Apple.
4. **Procurar calendários**, marque os que quer e **Adicionar**.

O iCloud guarda os calendários de cada conta num servidor próprio
(`pNN-caldav.icloud.com`), indicado por `caldav.icloud.com`; a senha vai a
esse servidor porque é o próprio `caldav.icloud.com` que o indica, por https.
Listas de lembretes não aparecem: só calendários de eventos.

Para cortar o acesso, revogue a senha em
**Início de sessão e segurança › Senhas específicas de apps**.

## Outlook.com e Microsoft 365 (somente leitura)

A Microsoft não oferece CalDAV: os eventos vêm do Microsoft Graph e ficam
somente leitura aqui. Crie e mude os eventos no Outlook; a próxima
sincronização os traz.

1. No calendário, **Adicionar conta › Microsoft…** e **Entrar com a
   Microsoft**.
2. A página de login da Microsoft abre no navegador. Escolha a conta
   (pessoal, de trabalho ou de escola) e permita a leitura dos calendários; a
   página diz quando o login terminou.
3. De volta ao calendário, marque os calendários que quer e **Adicionar**.

A senha da Microsoft fica só no navegador: o chaveiro guarda a permissão que
a Microsoft dá ao programa (um token de renovação, trocado a cada uso). Cada
sincronização baixa de novo os eventos de um ano para trás até dois anos à
frente; os mais antigos ou mais distantes não aparecem. Calendários que
outra pessoa compartilhou com você não entram na lista. A opção só aparece
quando o pacote foi compilado com o app do projeto
([docs/microsoft-oauth.md](microsoft-oauth.md)). Numa conta de trabalho ou
escola, a organização pode exigir que o administrador aprove o app antes.

Para cortar o acesso, remova o programa em
[Microsoft › Apps e serviços com acesso](https://account.live.com/consent/Manage)
(conta pessoal) ou em [Meus Aplicativos](https://myapplications.microsoft.com)
(conta de trabalho ou escola).

### Sem login: o link ICS

Sem a opção **Microsoft…**, ou quando a organização não aprova o app, dá para
ver os eventos assinando o link ICS que o Outlook publica:

1. No [Outlook na Web](https://outlook.live.com/calendar/) (ou
   `outlook.office.com` numa conta de trabalho ou escola), abra
   **Configurações › Calendário › Calendários compartilhados**.
2. Em **Publicar um calendário**, escolha o calendário e o nível de detalhe,
   e **Publicar**.
3. Copie o link **ICS** (não o HTML).
4. No calendário, **Calendários e contas… › Assinar…** e cole o link.

Quem tiver o link vê o calendário, sem senha: trate-o como uma senha. O
programa o guarda no chaveiro e o baixa de novo a cada hora. Numa conta de
trabalho ou escola, o administrador pode ter desligado a publicação, e aí a
seção não aparece, ou limitado o link a mostrar só livre e ocupado
([Microsoft](https://learn.microsoft.com/en-us/exchange/troubleshoot/outlook-on-the-web-issues/publish-calendar-option-missing-from-calendar-settings)).

Para cortar o acesso, volte à mesma página e escolha
**Cancelar publicação**: o link para de funcionar
([instruções da Microsoft](https://support.microsoft.com/pt-br/outlook/sharing/share-an-outlook-calendar-as-view-only-with-others)).

## Outro servidor CalDAV

**Adicionar conta › Outro servidor CalDAV…** aceita qualquer servidor CalDAV
(RFC 4791): o endereço do servidor ou de um calendário, o usuário e a senha.

## Senhas e privacidade

- A senha fica no chaveiro da sessão (o serviço Secret Service, como o
  GNOME Keyring), nunca num arquivo de configuração; de uma conta Google ou
  Microsoft, fica ali o token de renovação.
- A senha vai só para o servidor da conta, e em `http` sem criptografia só
  para este computador (`localhost`); fora dele, use `https`.
- Remover um calendário daqui manda a cópia local para a lixeira; os eventos
  continuam no servidor. A senha sai do chaveiro quando nenhum calendário
  daquela conta fica na lista.

## Quando não encontra os calendários

A mensagem sob **Procurar calendários**, ou na linha do calendário, diz o
motivo:

- **o servidor respondeu 401**: usuário ou senha recusados; confira o
  usuário e gere uma senha de app nova.
- **a senha só vai para outro computador por https**: o endereço começa com
  `http://`; troque por `https://`.
- **o Google (ou a Microsoft) não aceita mais este login; entre de novo**: o
  acesso foi retirado na conta ou expirou. Entre de novo em
  **Adicionar conta › Google…** (ou **Microsoft…**) com a mesma conta: o
  acesso dos calendários já adicionados se renova, e a janela pode ser
  fechada em seguida.
- **nenhum calendário de eventos ali**: a conta não tem calendários de
  eventos, ou o endereço aponta para outro serviço.
