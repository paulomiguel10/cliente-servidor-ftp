/*
 * cliente.c
 * Projeto RC 2026/S2 - Cliente FTP (Windows)
 * João Vitor e Paulo Miguel
 *
 * Thread principal: comandos e respostas (controle, TCP 20001)
 * Thread de dados:  aceita a conexão do servidor (modo ativo)
 *
 * Uso: cliente.exe [ip_servidor] [usuario]
 */
#include "protocolo.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static SOCKET             fd_controle = INVALID_SOCKET;
static SOCKET             fd_escuta   = INVALID_SOCKET;
static struct sockaddr_in end_servidor;
static uint32_t           seq         = 0;
static char               prompt[MAX_PAYLOAD + 1] = "?:/";
static CRITICAL_SECTION   cs_tela;

/* tarefa que a thread de dados executa quando o servidor conectar */
typedef struct {
    int  cmd;                  /* 0, CMD_ECHO, CMD_LS, CMD_GET ou CMD_PUT */
    char arquivo[MAX_PATH];
    int  modo_bin;
} Pendente;

static Pendente         pendente;
static CRITICAL_SECTION cs_pendente;
static int              modo_bin = 1;

static void definir_pendente(int cmd, const char *arquivo)
{
    EnterCriticalSection(&cs_pendente);
    pendente.cmd      = cmd;
    pendente.modo_bin = modo_bin;
    snprintf(pendente.arquivo, sizeof pendente.arquivo, "%s", arquivo ? arquivo : "");
    LeaveCriticalSection(&cs_pendente);
}

static void tela(const char *fmt, ...)
{
    va_list ap;
    EnterCriticalSection(&cs_tela);
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    fflush(stdout);
    LeaveCriticalSection(&cs_tela);
}

/* ---- canal de dados ---- */

/* recebe até RESP_FIM; grava em f ou mostra na tela. Retorna bytes ou -1 */
static long long receber_dados(SOCKET fd, FILE *f, int eco, const struct sockaddr_in *origem)
{
    Pacote *p = (Pacote *)malloc(sizeof *p);
    if (!p) return -1;
    long long total = 0;
    uint32_t esperado = 0;
    int ok = 0;

    while (receber_pacote(fd, p) == 1) {
        if (p->seq != esperado++) { tela("[dados] pacote fora de ordem\n"); break; }
        if (p->cmd == RESP_FIM)   { ok = 1; break; }
        if (p->cmd != RESP_DADOS) break;

        if (f) {
            if (fwrite(p->payload, 1, p->len, f) != p->len) break;
        } else if (eco) {
            tela("[canal de dados %s:%u] %s\n", inet_ntoa(origem->sin_addr),
                 ntohs(origem->sin_port), p->payload);
        } else {
            EnterCriticalSection(&cs_tela);
            fwrite(p->payload, 1, p->len, stdout);
            fflush(stdout);
            LeaveCriticalSection(&cs_tela);
        }
        total += p->len;
    }
    free(p);
    return ok ? total : -1;
}

static long long enviar_arquivo(SOCKET fd, FILE *f)
{
    char bloco[MAX_PAYLOAD];
    uint32_t s = 0;
    long long total = 0;
    size_t n;
    while ((n = fread(bloco, 1, sizeof bloco, f)) > 0) {
        if (enviar_pacote(fd, s++, RESP_DADOS, bloco, (uint32_t)n) != 0) return -1;
        total += (long long)n;
    }
    if (ferror(f)) return -1;
    if (enviar_pacote(fd, s++, RESP_FIM, NULL, 0) != 0) return -1;
    return total;
}

static DWORD WINAPI thread_dados(LPVOID arg)
{
    (void)arg;
    for (;;) {
        struct sockaddr_in origem;
        int tam = sizeof origem;
        SOCKET fd = accept(fd_escuta, (struct sockaddr *)&origem, &tam);
        if (fd == INVALID_SOCKET) break;   /* escuta fechada no QUIT */

        if (origem.sin_addr.s_addr != end_servidor.sin_addr.s_addr) {
            tela("[dados] conexão de %s recusada (não é o servidor)\n", inet_ntoa(origem.sin_addr));
            closesocket(fd);
            continue;
        }

        Pendente t;
        EnterCriticalSection(&cs_pendente);
        t = pendente;
        LeaveCriticalSection(&cs_pendente);

        long long bytes = -1;
        switch (t.cmd) {
        case CMD_ECHO:
            receber_dados(fd, NULL, 1, &origem);
            break;

        case CMD_LS:
            receber_dados(fd, NULL, 0, &origem);
            break;

        case CMD_GET: {
            FILE *f = fopen(t.arquivo, t.modo_bin ? "wb" : "w");
            if (!f) { tela("[dados] não foi possível criar %s\n", t.arquivo); break; }
            bytes = receber_dados(fd, f, 0, &origem);
            fclose(f);
            if (bytes < 0) { remove(t.arquivo); tela("[dados] GET falhou, arquivo descartado\n"); }
            else             tela("[dados] %lld bytes gravados em %s\n", bytes, t.arquivo);
            break;
        }

        case CMD_PUT: {
            FILE *f = fopen(t.arquivo, t.modo_bin ? "rb" : "r");
            if (!f) { tela("[dados] não foi possível abrir %s\n", t.arquivo); break; }
            bytes = enviar_arquivo(fd, f);
            fclose(f);
            if (bytes < 0) tela("[dados] PUT falhou\n");
            else           tela("[dados] %lld bytes enviados de %s\n", bytes, t.arquivo);
            break;
        }

        default:
            tela("[dados] conexão inesperada, ignorada\n");
        }
        closesocket(fd);   /* cliente fecha primeiro (TIME_WAIT fica aqui) */
    }
    return 0;
}

/* porta 0: o sistema escolhe uma porta livre */
static int criar_escuta_dados(void)
{
    fd_escuta = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd_escuta == INVALID_SOCKET) return -1;

    struct sockaddr_in end;
    memset(&end, 0, sizeof end);
    end.sin_family      = AF_INET;
    end.sin_addr.s_addr = htonl(INADDR_ANY);
    end.sin_port        = 0;
    if (bind(fd_escuta, (struct sockaddr *)&end, sizeof end) == SOCKET_ERROR) return -1;
    if (listen(fd_escuta, 4) == SOCKET_ERROR) return -1;

    int tam = sizeof end;
    getsockname(fd_escuta, (struct sockaddr *)&end, &tam);
    return ntohs(end.sin_port);
}

/* ---- canal de controle ---- */

static int esperar_resposta(Pacote *p)
{
    if (receber_pacote(fd_controle, p) != 1) {
        printf("Conexão com o servidor perdida.\n");
        exit(1);
    }
    return p->cmd;
}

static void mostrar(const Pacote *p)
{
    tela("%s %s\n", p->cmd == RESP_OK ? "[OK]" : "[ERRO]", p->payload);
}

static int codigo_do_comando(const char *palavra)
{
    if (!_stricmp(palavra, "quit"))   return CMD_QUIT;
    if (!_stricmp(palavra, "get"))    return CMD_GET;
    if (!_stricmp(palavra, "put"))    return CMD_PUT;
    if (!_stricmp(palavra, "bin"))    return CMD_BIN;
    if (!_stricmp(palavra, "ascii"))  return CMD_ASCII;
    if (!_stricmp(palavra, "ls"))     return CMD_LS;
    if (!_stricmp(palavra, "delete")) return CMD_DELETE;
    if (!_stricmp(palavra, "echo"))   return CMD_ECHO;
    return -1;
}

static void ajuda(void)
{
    tela("Comandos: ls | get <arq> | put <arq> | delete <arq> | bin | ascii | echo <texto> | quit\n");
}

int main(int argc, char **argv)
{
    SetConsoleOutputCP(CP_UTF8);
    InitializeCriticalSection(&cs_tela);
    InitializeCriticalSection(&cs_pendente);
    if (iniciar_winsock() < 0) return 1;

    const char *ip = argc > 1 ? argv[1] : "127.0.0.1";
    char usuario[MAX_NOME];

    if (argc > 2) {
        snprintf(usuario, sizeof usuario, "%s", argv[2]);
    } else {
        printf("Usuário: ");
        fflush(stdout);
        if (!fgets(usuario, sizeof usuario, stdin)) return 1;
        usuario[strcspn(usuario, "\r\n")] = '\0';
    }

    fd_controle = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    memset(&end_servidor, 0, sizeof end_servidor);
    end_servidor.sin_family      = AF_INET;
    end_servidor.sin_port        = htons(PORTA_CONTROLE);
    end_servidor.sin_addr.s_addr = inet_addr(ip);
    if (end_servidor.sin_addr.s_addr == INADDR_NONE) { printf("IP inválido: %s\n", ip); return 1; }
    if (connect(fd_controle, (struct sockaddr *)&end_servidor, sizeof end_servidor) == SOCKET_ERROR) {
        printf("Não foi possível conectar em %s:%d (erro %d)\n", ip, PORTA_CONTROLE, WSAGetLastError());
        return 1;
    }

    Pacote *p = (Pacote *)malloc(sizeof *p);
    if (!p) return 1;
    esperar_resposta(p);
    mostrar(p);
    if (p->cmd != RESP_OK) { closesocket(fd_controle); WSACleanup(); return 1; }

    int porta_dados = criar_escuta_dados();
    if (porta_dados < 0) { printf("Falha ao abrir escuta de dados (erro %d)\n", WSAGetLastError()); return 1; }
    HANDLE th = CreateThread(NULL, 0, thread_dados, NULL, 0, NULL);

    enviar_texto(fd_controle, seq++, CMD_LOGIN, usuario);
    if (esperar_resposta(p) != RESP_OK) { mostrar(p); return 1; }
    snprintf(prompt, sizeof prompt, "%s", p->payload);

    char txt[16];
    snprintf(txt, sizeof txt, "%d", porta_dados);
    enviar_texto(fd_controle, seq++, CMD_PORTA, txt);
    esperar_resposta(p);
    mostrar(p);

    ajuda();

    char linha[MAX_PAYLOAD + 64];
    for (;;) {
        tela("%s> ", prompt);

        if (!fgets(linha, sizeof linha, stdin)) strcpy(linha, "quit");
        linha[strcspn(linha, "\r\n")] = '\0';

        char *cmd = linha;
        while (isspace((unsigned char)*cmd)) cmd++;
        if (*cmd == '\0') continue;

        char *arg = cmd;
        while (*arg && !isspace((unsigned char)*arg)) arg++;
        if (*arg) { *arg++ = '\0'; while (isspace((unsigned char)*arg)) arg++; }
        for (size_t n = strlen(arg); n > 0 && isspace((unsigned char)arg[n - 1]); n--) arg[n - 1] = '\0';

        if (!_stricmp(cmd, "help") || !strcmp(cmd, "?")) { ajuda(); continue; }

        int codigo = codigo_do_comando(cmd);
        if (codigo < 0) { tela("Comando desconhecido: %s\n", cmd); ajuda(); continue; }

        if ((codigo == CMD_GET || codigo == CMD_PUT || codigo == CMD_DELETE) && *arg == '\0') {
            tela("Uso: %s <arquivo>\n", cmd);
            continue;
        }

        if (codigo == CMD_PUT) {
            FILE *f = fopen(arg, "rb");
            if (!f) { tela("[ERRO] Arquivo local não encontrado: %s\n", arg); continue; }
            fclose(f);
        }

        if (codigo == CMD_ECHO || codigo == CMD_LS || codigo == CMD_GET || codigo == CMD_PUT)
            definir_pendente(codigo, arg);

        enviar_texto(fd_controle, seq++, (uint8_t)codigo, arg);
        esperar_resposta(p);
        definir_pendente(0, NULL);
        mostrar(p);

        if (p->cmd == RESP_OK && codigo == CMD_BIN)   modo_bin = 1;
        if (p->cmd == RESP_OK && codigo == CMD_ASCII) modo_bin = 0;
        if (codigo == CMD_QUIT) break;
    }

    closesocket(fd_escuta);
    if (th) { WaitForSingleObject(th, 3000); CloseHandle(th); }
    closesocket(fd_controle);
    free(p);
    WSACleanup();
    return 0;
}
