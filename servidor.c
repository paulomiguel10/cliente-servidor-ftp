/*
 * servidor.c — Servidor FTP — WINDOWS
 *
 * - Escuta comandos na porta 20001/TCP (canal de controle).
 * - Modo ATIVO: para transferir dados, o servidor abre a conexão a partir da
 *   porta 20000/TCP até a porta de dados informada pelo cliente.
 * - Aceita até MAX_CLIENTES sessões simultâneas (uma thread por cliente).
 * - Mantém uma tabela de controle com login e endereço socket de cada cliente.
 * - Confere o endereço socket de origem a cada comando recebido.
 * - Cada cliente usa 2 threads no servidor: a de controle (sessao_thread) e
 *   uma thread de transferência criada para cada uso do canal de dados.
 * - Comandos: LOGIN, PORTA, ECHO, LS, GET, PUT, DELETE, BIN, ASCII, QUIT.
 *
 * Uso: servidor.exe [pasta_servida]
 */
#include "protocolo.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

/* ---------- Tabela de controle ---------- */
typedef struct {
    int                ativo;          /* 1 = posição em uso                  */
    int                logado;         /* 1 = já fez LOGIN                    */
    SOCKET             fd;             /* socket do canal de controle         */
    char               usuario[MAX_NOME];
    struct sockaddr_in end;            /* endereço socket do cliente (login)  */
    uint16_t           porta_dados;    /* porta onde o cliente espera dados   */
    int                modo_bin;       /* 1 = BINARY, 0 = ASCII               */
    uint32_t           seq;            /* próximo nº de sequência a enviar    */
} Sessao;

static Sessao           tabela[MAX_CLIENTES];
static CRITICAL_SECTION cs_tabela;     /* "mutex" do Windows */
static CRITICAL_SECTION cs_log;

static char nome_maquina[256];
static char dir_servidor[MAX_PATH];

/* ---------- Utilidades ---------- */
static void logf_(const char *fmt, ...)
{
    va_list ap;
    EnterCriticalSection(&cs_log);
    va_start(ap, fmt);
    printf("[servidor] ");
    vprintf(fmt, ap);
    printf("\n");
    fflush(stdout);
    va_end(ap);
    LeaveCriticalSection(&cs_log);
}

static const char *end_str(const struct sockaddr_in *a, char *buf, size_t n)
{
    snprintf(buf, n, "%s:%u", inet_ntoa(a->sin_addr), ntohs(a->sin_port));
    return buf;
}

static int mesmo_endereco(const struct sockaddr_in *a, const struct sockaddr_in *b)
{
    return a->sin_addr.s_addr == b->sin_addr.s_addr && a->sin_port == b->sin_port;
}

static int sessoes_ativas(void)
{
    int n = 0;
    for (int i = 0; i < MAX_CLIENTES; i++) n += tabela[i].ativo;
    return n;
}

static void imprimir_tabela(void)
{
    char buf[64];
    EnterCriticalSection(&cs_tabela);
    EnterCriticalSection(&cs_log);
    printf("[servidor] ---- Tabela de controle (%d/%d) ----\n", sessoes_ativas(), MAX_CLIENTES);
    for (int i = 0; i < MAX_CLIENTES; i++) {
        if (!tabela[i].ativo) continue;
        printf("[servidor]   #%d  login=%-12s  socket=%s  porta_dados=%u  modo=%s\n",
               i, tabela[i].logado ? tabela[i].usuario : "(sem login)",
               end_str(&tabela[i].end, buf, sizeof buf), tabela[i].porta_dados,
               tabela[i].modo_bin ? "BIN" : "ASCII");
    }
    fflush(stdout);
    LeaveCriticalSection(&cs_log);
    LeaveCriticalSection(&cs_tabela);
}

/* Envia resposta pelo canal de controle, com nº de sequência da sessão. */
static int responder(Sessao *s, uint8_t cod, const char *msg)
{
    return enviar_texto(s->fd, s->seq++, cod, msg);
}

static int responderf(Sessao *s, uint8_t cod, const char *fmt, ...)
{
    char msg[MAX_PAYLOAD];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    return responder(s, cod, msg);
}

/* Só aceita nomes simples de arquivo: impede sair da pasta servida
 * (ex.: "..\..\Windows\arquivo" ou "C:\arquivo"). */
static int nome_valido(const char *nome)
{
    if (!nome || !*nome) return 0;
    if (strlen(nome) >= MAX_PATH - 8) return 0;
    if (strstr(nome, "..")) return 0;
    if (strpbrk(nome, "/\\:*?\"<>|")) return 0;
    return 1;
}

static int eh_pasta(const char *nome)
{
    DWORD a = GetFileAttributesA(nome);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

/* ---------- Canal de dados (modo ativo) ---------- */

/* Abre conexão DO servidor (porta local 20000) PARA o cliente. */
static SOCKET abrir_canal_dados(const Sessao *s)
{
    SOCKET fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd == INVALID_SOCKET) return INVALID_SOCKET;

    /* Vários clientes usam a porta 20000 do servidor ao mesmo tempo:
     * SO_REUSEADDR permite vários sockets presos à mesma porta local.
     * Cada conexão continua única porque o destino (IP:porta do cliente) muda. */
    BOOL um = TRUE;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&um, sizeof um);

    DWORD tempo = 15000;   /* 15 s (no Windows o timeout é em milissegundos) */
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tempo, sizeof tempo);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, (const char *)&tempo, sizeof tempo);

    struct sockaddr_in local;
    memset(&local, 0, sizeof local);
    local.sin_family      = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    local.sin_port        = htons(PORTA_DADOS);
    if (bind(fd, (struct sockaddr *)&local, sizeof local) == SOCKET_ERROR) {
        logf_("bind na porta %d falhou (erro %d)", PORTA_DADOS, WSAGetLastError());
        closesocket(fd);
        return INVALID_SOCKET;
    }

    struct sockaddr_in destino = s->end;            /* mesmo IP do cliente  */
    destino.sin_port = htons(s->porta_dados);       /* porta de dados dele  */
    if (connect(fd, (struct sockaddr *)&destino, sizeof destino) == SOCKET_ERROR) {
        logf_("connect no canal de dados falhou (erro %d)", WSAGetLastError());
        closesocket(fd);
        return INVALID_SOCKET;
    }
    return fd;
}

/* Fecha o canal de dados deixando o CLIENTE fechar primeiro.
 * Quem fecha primeiro fica em TIME_WAIT (no Windows, até 4 min); se fosse o
 * servidor, a próxima conexão 20000 -> mesma porta do cliente falharia. */
static void fechar_canal_dados(SOCKET fd)
{
    char lixo[64];
    while (recv(fd, lixo, sizeof lixo, 0) > 0) { /* espera o cliente fechar */ }
    closesocket(fd);
}

/* ---------- Thread de transferência ---------- */

typedef enum { T_TEXTO, T_ENVIAR_ARQ, T_RECEBER_ARQ } TipoTransf;

typedef struct {
    Sessao     *s;
    TipoTransf  tipo;
    const char *texto;      /* T_TEXTO: conteúdo a enviar (ECHO, LS)  */
    size_t      tam_texto;
    FILE       *arq;        /* T_ENVIAR_ARQ (GET) / T_RECEBER_ARQ (PUT) */
    long long   bytes;      /* bytes transferidos                      */
    int         resultado;  /* 0 = ok, -1 = erro                       */
} Transferencia;

static DWORD WINAPI thread_dados(LPVOID arg)
{
    Transferencia *t = (Transferencia *)arg;
    t->resultado = -1;
    t->bytes     = 0;

    SOCKET fd = abrir_canal_dados(t->s);
    if (fd == INVALID_SOCKET) return 0;

    uint32_t seq = 0;
    int ok = 1;

    if (t->tipo == T_TEXTO) {
        /* Envia o texto em blocos de até MAX_PAYLOAD bytes. */
        size_t pos = 0;
        while (ok && pos < t->tam_texto) {
            size_t n = t->tam_texto - pos;
            if (n > MAX_PAYLOAD) n = MAX_PAYLOAD;
            ok = enviar_pacote(fd, seq++, RESP_DADOS, t->texto + pos, (uint32_t)n) == 0;
            pos += n;
        }
        t->bytes = (long long)pos;
        if (ok) ok = enviar_pacote(fd, seq++, RESP_FIM, NULL, 0) == 0;

    } else if (t->tipo == T_ENVIAR_ARQ) {
        /* GET: lê o arquivo em blocos e envia cada bloco num pacote. */
        char bloco[MAX_PAYLOAD];
        size_t n;
        while (ok && (n = fread(bloco, 1, sizeof bloco, t->arq)) > 0) {
            ok = enviar_pacote(fd, seq++, RESP_DADOS, bloco, (uint32_t)n) == 0;
            t->bytes += (long long)n;
        }
        if (ok && ferror(t->arq)) ok = 0;
        if (ok) ok = enviar_pacote(fd, seq++, RESP_FIM, NULL, 0) == 0;

    } else { /* T_RECEBER_ARQ */
        /* PUT: recebe pacotes até RESP_FIM e grava no arquivo. */
        Pacote *p = (Pacote *)malloc(sizeof *p);
        ok = p != NULL;
        int fim = 0;
        while (ok && !fim) {
            if (receber_pacote(fd, p) != 1)  { ok = 0; break; }
            if (p->seq != seq++)             { logf_("PUT: pacote fora de ordem"); ok = 0; break; }
            if (p->cmd == RESP_FIM)          { fim = 1; break; }
            if (p->cmd != RESP_DADOS)        { ok = 0; break; }
            if (fwrite(p->payload, 1, p->len, t->arq) != p->len) { ok = 0; break; }
            t->bytes += p->len;
        }
        free(p);
        ok = ok && fim;
    }

    fechar_canal_dados(fd);
    t->resultado = ok ? 0 : -1;
    return 0;
}

/* Cria a segunda thread (transferência) e espera ela terminar. */
static int transferir(Transferencia *t)
{
    HANDLE th = CreateThread(NULL, 0, thread_dados, t, 0, NULL);
    if (!th) return -1;
    WaitForSingleObject(th, INFINITE);
    CloseHandle(th);
    return t->resultado;
}

/* ---------- Tratamento dos comandos ---------- */

static void cmd_login(Sessao *s, const Pacote *p)
{
    if (p->len == 0) { responder(s, RESP_ERRO, "Informe o nome do usuário"); return; }

    struct sockaddr_in origem;
    int tam = sizeof origem;
    getpeername(s->fd, (struct sockaddr *)&origem, &tam);

    EnterCriticalSection(&cs_tabela);
    snprintf(s->usuario, sizeof s->usuario, "%.*s", MAX_NOME - 1, p->payload); /* guarda o usuário */
    s->end    = origem;                                                         /* guarda o socket  */
    s->logado = 1;
    LeaveCriticalSection(&cs_tabela);

    char buf[64];
    logf_("LOGIN de '%s' a partir de %s", s->usuario, end_str(&s->end, buf, sizeof buf));

    /* A resposta leva "maquina:/diretorio/" para o cliente montar o prompt. */
    char prompt[sizeof nome_maquina + sizeof dir_servidor + 2];
    snprintf(prompt, sizeof prompt, "%s:%s/", nome_maquina, dir_servidor);
    responder(s, RESP_OK, prompt);
}

static void cmd_porta(Sessao *s, const Pacote *p)
{
    long porta = strtol(p->payload, NULL, 10);
    if (porta <= 0 || porta > 65535) { responder(s, RESP_ERRO, "Porta de dados inválida"); return; }

    EnterCriticalSection(&cs_tabela);
    s->porta_dados = (uint16_t)porta;
    LeaveCriticalSection(&cs_tabela);

    logf_("'%s' espera dados na porta %ld", s->usuario, porta);
    responder(s, RESP_OK, "Porta de dados registrada");
    imprimir_tabela();
}

static void cmd_echo(Sessao *s, const Pacote *p)
{
    Transferencia t = {0};
    t.s = s; t.tipo = T_TEXTO; t.texto = p->payload; t.tam_texto = p->len;

    if (transferir(&t) == 0) {
        logf_("ECHO de '%s' enviado pelo canal de dados (porta %d)", s->usuario, PORTA_DADOS);
        responder(s, RESP_OK, "ECHO enviado pelo canal de dados");
    } else {
        responder(s, RESP_ERRO, "Falha no canal de dados");
    }
}

/* LS: monta a lista de arquivos da pasta e envia pelo canal de dados. */
static void cmd_ls(Sessao *s)
{
    size_t cap = 4096, tam = 0;
    char  *lista = (char *)malloc(cap);
    if (!lista) { responder(s, RESP_ERRO, "Sem memória"); return; }
    lista[0] = '\0';

    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA("*", &fd);
    int qtd = 0;
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
            char linha[MAX_PATH + 64];
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                snprintf(linha, sizeof linha, "  %-40s <DIR>\n", fd.cFileName);
            } else {
                unsigned long long t = ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
                snprintf(linha, sizeof linha, "  %-40s %12" PRIu64 " bytes\n", fd.cFileName, (uint64_t)t);
            }
            size_t n = strlen(linha);
            if (tam + n + 1 > cap) {
                cap *= 2;
                char *novo = (char *)realloc(lista, cap);
                if (!novo) break;
                lista = novo;
            }
            memcpy(lista + tam, linha, n + 1);
            tam += n;
            qtd++;
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    if (qtd == 0) { strcpy(lista, "  (pasta vazia)\n"); tam = strlen(lista); }

    Transferencia t = {0};
    t.s = s; t.tipo = T_TEXTO; t.texto = lista; t.tam_texto = tam;

    if (transferir(&t) == 0) {
        logf_("LS de '%s': %d itens", s->usuario, qtd);
        responderf(s, RESP_OK, "LS: %d itens", qtd);
    } else {
        responder(s, RESP_ERRO, "Falha no canal de dados");
    }
    free(lista);
}

/* GET: servidor -> cliente */
static void cmd_get(Sessao *s, const Pacote *p)
{
    const char *nome = p->payload;
    if (!nome_valido(nome)) { responder(s, RESP_ERRO, "Nome de arquivo inválido"); return; }
    if (eh_pasta(nome))     { responder(s, RESP_ERRO, "É uma pasta, não um arquivo"); return; }

    /* BIN: bytes exatos. ASCII: modo texto (o Windows converte \r\n <-> \n). */
    FILE *f = fopen(nome, s->modo_bin ? "rb" : "r");
    if (!f) { responderf(s, RESP_ERRO, "Arquivo não encontrado: %s", nome); return; }

    Transferencia t = {0};
    t.s = s; t.tipo = T_ENVIAR_ARQ; t.arq = f;
    int r = transferir(&t);
    fclose(f);

    if (r == 0) {
        logf_("GET '%s' por '%s': %lld bytes (%s)", nome, s->usuario, t.bytes, s->modo_bin ? "BIN" : "ASCII");
        responderf(s, RESP_OK, "GET %s: %lld bytes enviados (%s)", nome, t.bytes, s->modo_bin ? "BIN" : "ASCII");
    } else {
        responderf(s, RESP_ERRO, "GET %s: falha no canal de dados", nome);
    }
}

/* PUT: cliente -> servidor. Grava primeiro em "nome.part" e só renomeia
 * no fim, para não destruir o arquivo antigo se a transferência falhar. */
static void cmd_put(Sessao *s, const Pacote *p)
{
    const char *nome = p->payload;
    if (!nome_valido(nome)) { responder(s, RESP_ERRO, "Nome de arquivo inválido"); return; }
    if (eh_pasta(nome))     { responder(s, RESP_ERRO, "Já existe uma pasta com esse nome"); return; }

    char temp[MAX_PATH];
    snprintf(temp, sizeof temp, "%s.part", nome);
    FILE *f = fopen(temp, s->modo_bin ? "wb" : "w");
    if (!f) { responderf(s, RESP_ERRO, "Não foi possível criar %s", nome); return; }

    Transferencia t = {0};
    t.s = s; t.tipo = T_RECEBER_ARQ; t.arq = f;
    int r = transferir(&t);
    if (fclose(f) != 0) r = -1;

    if (r == 0 && MoveFileExA(temp, nome, MOVEFILE_REPLACE_EXISTING)) {
        logf_("PUT '%s' por '%s': %lld bytes (%s)", nome, s->usuario, t.bytes, s->modo_bin ? "BIN" : "ASCII");
        responderf(s, RESP_OK, "PUT %s: %lld bytes recebidos (%s)", nome, t.bytes, s->modo_bin ? "BIN" : "ASCII");
    } else {
        remove(temp);
        responderf(s, RESP_ERRO, "PUT %s: transferência falhou", nome);
    }
}

static void cmd_delete(Sessao *s, const Pacote *p)
{
    const char *nome = p->payload;
    if (!nome_valido(nome)) { responder(s, RESP_ERRO, "Nome de arquivo inválido"); return; }
    if (eh_pasta(nome))     { responder(s, RESP_ERRO, "DELETE só apaga arquivos, não pastas"); return; }

    if (remove(nome) == 0) {
        logf_("DELETE '%s' por '%s'", nome, s->usuario);
        responderf(s, RESP_OK, "Arquivo %s apagado", nome);
    } else {
        responderf(s, RESP_ERRO, "Não foi possível apagar %s (não existe ou está em uso)", nome);
    }
}

static void cmd_modo(Sessao *s, int bin)
{
    EnterCriticalSection(&cs_tabela);
    s->modo_bin = bin;
    LeaveCriticalSection(&cs_tabela);
    responder(s, RESP_OK, bin ? "Modo de transferência: BINARY" : "Modo de transferência: ASCII");
}

/* ---------- Thread de controle de cada cliente ---------- */
static DWORD WINAPI sessao_thread(LPVOID arg)
{
    Sessao *s = (Sessao *)arg;
    Pacote *p = (Pacote *)malloc(sizeof *p);
    char    buf[64];

    while (p && receber_pacote(s->fd, p) == 1) {

        /* Requisito: verificar o endereço socket de origem de cada comando. */
        if (s->logado) {
            struct sockaddr_in origem;
            int tam = sizeof origem;
            getpeername(s->fd, (struct sockaddr *)&origem, &tam);
            if (!mesmo_endereco(&origem, &s->end)) {
                logf_("Comando de origem desconhecida (%s) recusado", end_str(&origem, buf, sizeof buf));
                responder(s, RESP_ERRO, "Endereço de origem não confere com o login");
                continue;
            }
        } else if (p->cmd != CMD_LOGIN && p->cmd != CMD_QUIT) {
            responder(s, RESP_ERRO, "Faça LOGIN primeiro");
            continue;
        }

        logf_("<- %s  seq=%u  cmd=%s  payload=\"%s\"",
              s->logado ? s->usuario : "?", p->seq, nome_cmd(p->cmd), p->payload);

        if (p->cmd == CMD_QUIT) {
            responder(s, RESP_OK, "Até logo!");
            break;
        }

        /* Comandos que usam o canal de dados precisam da porta do cliente. */
        if ((p->cmd == CMD_ECHO || p->cmd == CMD_LS || p->cmd == CMD_GET || p->cmd == CMD_PUT)
            && s->porta_dados == 0) {
            responder(s, RESP_ERRO, "Porta de dados não informada");
            continue;
        }

        switch (p->cmd) {
        case CMD_LOGIN:  cmd_login(s, p);  break;
        case CMD_PORTA:  cmd_porta(s, p);  break;
        case CMD_ECHO:   cmd_echo(s, p);   break;
        case CMD_LS:     cmd_ls(s);        break;
        case CMD_GET:    cmd_get(s, p);    break;
        case CMD_PUT:    cmd_put(s, p);    break;
        case CMD_DELETE: cmd_delete(s, p); break;
        case CMD_BIN:    cmd_modo(s, 1);   break;
        case CMD_ASCII:  cmd_modo(s, 0);   break;
        default:         responder(s, RESP_ERRO, "Comando desconhecido");
        }
    }
    free(p);

    logf_("Sessão de '%s' (%s) encerrada", s->logado ? s->usuario : "?",
          end_str(&s->end, buf, sizeof buf));
    closesocket(s->fd);
    EnterCriticalSection(&cs_tabela);
    memset(s, 0, sizeof *s);              /* libera a posição na tabela */
    LeaveCriticalSection(&cs_tabela);
    imprimir_tabela();
    return 0;
}

/* ---------- main ---------- */
int main(int argc, char **argv)
{
    SetConsoleOutputCP(CP_UTF8);          /* acentos corretos no console */
    InitializeCriticalSection(&cs_tabela);
    InitializeCriticalSection(&cs_log);
    if (iniciar_winsock() < 0) return 1;

    if (argc > 1 && !SetCurrentDirectoryA(argv[1])) {
        printf("Pasta não encontrada: %s\n", argv[1]);
        return 1;
    }
    GetCurrentDirectoryA(sizeof dir_servidor, dir_servidor);
    for (char *c = dir_servidor; *c; c++) if (*c == '\\') *c = '/';   /* C:/pasta/ */
    gethostname(nome_maquina, sizeof nome_maquina);

    SOCKET srv = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (srv == INVALID_SOCKET) { printf("socket falhou (erro %d)\n", WSAGetLastError()); return 1; }

    struct sockaddr_in end;
    memset(&end, 0, sizeof end);
    end.sin_family      = AF_INET;
    end.sin_addr.s_addr = htonl(INADDR_ANY);
    end.sin_port        = htons(PORTA_CONTROLE);
    if (bind(srv, (struct sockaddr *)&end, sizeof end) == SOCKET_ERROR) {
        printf("bind na porta %d falhou (erro %d). Já existe um servidor aberto?\n",
               PORTA_CONTROLE, WSAGetLastError());
        return 1;
    }
    if (listen(srv, 16) == SOCKET_ERROR) { printf("listen falhou (erro %d)\n", WSAGetLastError()); return 1; }

    logf_("Máquina %s, diretório %s", nome_maquina, dir_servidor);
    logf_("Aguardando clientes na porta %d/TCP (dados pela porta %d/TCP, modo ativo)",
          PORTA_CONTROLE, PORTA_DADOS);

    for (;;) {
        struct sockaddr_in cli;
        int tam = sizeof cli;
        SOCKET fd = accept(srv, (struct sockaddr *)&cli, &tam);
        if (fd == INVALID_SOCKET) { logf_("accept falhou (erro %d)", WSAGetLastError()); continue; }

        char buf[64];
        end_str(&cli, buf, sizeof buf);

        /* Procura uma posição livre na tabela de controle. */
        EnterCriticalSection(&cs_tabela);
        int livre = -1;
        for (int i = 0; i < MAX_CLIENTES; i++)
            if (!tabela[i].ativo) { livre = i; break; }
        if (livre >= 0) {
            memset(&tabela[livre], 0, sizeof tabela[livre]);
            tabela[livre].ativo    = 1;
            tabela[livre].fd       = fd;
            tabela[livre].end      = cli;
            tabela[livre].modo_bin = 1;   /* padrão: BINARY */
        }
        LeaveCriticalSection(&cs_tabela);

        if (livre < 0) {
            logf_("Conexão de %s recusada: Número de usuários excedido", buf);
            enviar_texto(fd, 0, RESP_ERRO, "Número de usuários excedido");
            closesocket(fd);
            continue;
        }

        logf_("Conexão de %s aceita (sessão #%d)", buf, livre);
        responder(&tabela[livre], RESP_OK, "Conexão estabelecida com sucesso");

        HANDLE th = CreateThread(NULL, 0, sessao_thread, &tabela[livre], 0, NULL);
        if (!th) {
            closesocket(fd);
            EnterCriticalSection(&cs_tabela);
            memset(&tabela[livre], 0, sizeof tabela[livre]);
            LeaveCriticalSection(&cs_tabela);
            continue;
        }
        CloseHandle(th);   /* a thread continua rodando sozinha (detach) */
    }
}
