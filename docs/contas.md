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

1. No Nextcloud, abra **Configurações › Segurança › Dispositivos e sessões**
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

## Outro servidor CalDAV

**Adicionar conta › Outro servidor CalDAV…** aceita qualquer servidor CalDAV
(RFC 4791): o endereço do servidor ou de um calendário, o usuário e a senha.

## Senhas e privacidade

- A senha fica no chaveiro da sessão (o serviço Secret Service, como o
  GNOME Keyring), nunca num arquivo de configuração; de uma conta Google,
  fica ali o token de renovação.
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
- **o Google não aceita mais este login; entre de novo**: o acesso foi
  retirado na Conta do Google ou expirou. Entre de novo em
  **Adicionar conta › Google…** com a mesma conta: o acesso dos calendários
  já adicionados se renova, e a janela pode ser fechada em seguida.
- **nenhum calendário de eventos ali**: a conta não tem calendários de
  eventos, ou o endereço aponta para outro serviço.
