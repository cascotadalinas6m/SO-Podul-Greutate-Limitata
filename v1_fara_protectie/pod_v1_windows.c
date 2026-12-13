#define __USE_MINGW_ANSI_STDIO 1
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <windows.h>

/* Greutatea maxima admisa simultan pe pod (in tone) pentru varianta 4,5* */
#define W_MAX 5
#define MAX_FIRE 256

typedef struct {
    int id;
    char sens;          /* 'N' (nord -> sud) sau 'S' (sud -> nord) */
    int greutate;       /* 1, 2 sau 3 tone */
    int delay_start_ms; /* dupa cat timp ajunge masina la pod */
    int durata_ms;      /* cat dureaza traversarea podului */
} MasinaArgs;

/* Mecanismele de sincronizare cerute de varianta 4,5* pe Windows: mutex + evenimente */
static HANDLE mtx;
static HANDLE lista_asteptare[MAX_FIRE];
static int nr_asteptare = 0;

/* Starea curenta a podului (protejata mereu de mutex-ul mtx) */
static int pe_pod = 0;          /* cate masini sunt pe pod in acest moment */
static int greutate_pe_pod = 0; /* suma greutatilor masinilor aflate pe pod */
static char sens_curent = 0;    /* 'N', 'S' sau 0 daca podul este gol */

static FILE *log_file = NULL;
static LARGE_INTEGER freq;
static LARGE_INTEGER t_start;

/* Calculeaza timpul scurs de la start in microsecunde pe Windows */
static long long get_timestamp_us(void) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (long long)((now.QuadPart - t_start.QuadPart) * 1000000LL / freq.QuadPart);
}

/*
 * Scrie o linie in fisierul de log in formatul exact din enunt:
 * timestamp_us id_fir N|S greutate NORM|AMB REQ|ENTER|EXIT greutate_pe_pod
 */
static void scrie_log(int id, char sens, int greutate, const char *eveniment, int g_pod) {
    long long ts = get_timestamp_us();
    fprintf(log_file, "%lld %d %c %d NORM %s %d\n",
            ts, id, sens, greutate, eveniment, g_pod);
    fflush(log_file);
}

/*
 * Conditia de intrare in Versiunea 1 (fara protectie la infometare):
 * Masina intra daca podul e gol SAU daca se circula in sensul ei si mai incape.
 */
static int poate_intra(char sens, int greutate) {
    if (pe_pod == 0) {
        return 1;
    }
    if (sens_curent == sens && (greutate_pe_pod + greutate <= W_MAX)) {
        return 1;
    }
    return 0;
}

/* Inregistreaza evenimentul firului curent in lista de asteptare (sub mutex) */
static void adauga_asteptare(HANDLE ev) {
    if (nr_asteptare < MAX_FIRE) {
        lista_asteptare[nr_asteptare++] = ev;
    }
}

/* Trezeste toate firele care asteapta (echivalent pthread_cond_broadcast) */
static void trezeste_toti(void) {
    for (int i = 0; i < nr_asteptare; i++) {
        SetEvent(lista_asteptare[i]);
    }
    nr_asteptare = 0;
}

static DWORD WINAPI fir_masina(LPVOID arg) {
    MasinaArgs *m = (MasinaArgs *)arg;

    /* Cream un eveniment auto-reset propriu acestui fir pentru asteptare fara busy-waiting */
    HANDLE ev = CreateEvent(NULL, FALSE, FALSE, NULL);

    /* Simulam sosirea treptata a masinilor la pod */
    if (m->delay_start_ms > 0) {
        Sleep((DWORD)m->delay_start_ms);
    }

    WaitForSingleObject(mtx, INFINITE);

    /* 1. Masina ajunge la pod si cere accesul */
    scrie_log(m->id, m->sens, m->greutate, "REQ", greutate_pe_pod);

    /*
     * 2. Cat timp nu poate intra, firul isi adauga evenimentul in lista,
     * elibereaza mutex-ul si adoarme pe WaitForSingleObject (fara consum CPU).
     */
    while (!poate_intra(m->sens, m->greutate)) {
        adauga_asteptare(ev);
        ReleaseMutex(mtx);
        WaitForSingleObject(ev, INFINITE);
        WaitForSingleObject(mtx, INFINITE);
    }

    /* 3. Masina a primit accesul si intra pe pod */
    if (pe_pod == 0) {
        sens_curent = m->sens;
    }
    pe_pod++;
    greutate_pe_pod += m->greutate;
    scrie_log(m->id, m->sens, m->greutate, "ENTER", greutate_pe_pod);

    ReleaseMutex(mtx);

    /* 4. Traverseaza podul un timp finit */
    if (m->durata_ms > 0) {
        Sleep((DWORD)m->durata_ms);
    }

    /* 5. Masina iese de pe pod si anunta toate firele care asteapta */
    WaitForSingleObject(mtx, INFINITE);

    pe_pod--;
    greutate_pe_pod -= m->greutate;
    if (pe_pod == 0) {
        sens_curent = 0;
    }
    scrie_log(m->id, m->sens, m->greutate, "EXIT", greutate_pe_pod);

    trezeste_toti();
    ReleaseMutex(mtx);

    CloseHandle(ev);
    free(m);
    return 0;
}

int main(int argc, char *argv[]) {
    const char *mod = (argc > 1) ? argv[1] : "random";
    const char *nume_log = "log_v1_windows.txt";

    int nr_masini = 20;
    MasinaArgs **lista = NULL;

    if (strcmp(mod, "opusa") == 0) {
        nume_log = "log_starvation_opusa_win.txt";
        nr_masini = 14;
        lista = malloc((size_t)nr_masini * sizeof(MasinaArgs *));

        lista[0] = malloc(sizeof(MasinaArgs));
        *lista[0] = (MasinaArgs){1, 'N', 2, 0, 120};

        lista[1] = malloc(sizeof(MasinaArgs));
        *lista[1] = (MasinaArgs){2, 'S', 1, 20, 80};

        for (int i = 2; i < nr_masini; i++) {
            lista[i] = malloc(sizeof(MasinaArgs));
            *lista[i] = (MasinaArgs){i + 1, 'N', 2, 35 * (i - 1), 110};
        }
    } else if (strcmp(mod, "greutate") == 0) {
        nume_log = "log_starvation_greutate_win.txt";
        nr_masini = 11;
        lista = malloc((size_t)nr_masini * sizeof(MasinaArgs *));

        lista[0] = malloc(sizeof(MasinaArgs));
        *lista[0] = (MasinaArgs){1, 'N', 1, 0, 300};

        lista[1] = malloc(sizeof(MasinaArgs));
        *lista[1] = (MasinaArgs){2, 'N', 2, 10, 300};

        lista[2] = malloc(sizeof(MasinaArgs));
        *lista[2] = (MasinaArgs){3, 'N', 3, 25, 100};

        for (int i = 3; i < nr_masini; i++) {
            lista[i] = malloc(sizeof(MasinaArgs));
            *lista[i] = (MasinaArgs){i + 1, 'N', 1, 40 + (i - 3) * 30, 65};
        }
    } else {
        srand((unsigned int)time(NULL));
        nr_masini = 30;
        lista = malloc((size_t)nr_masini * sizeof(MasinaArgs *));
        for (int i = 0; i < nr_masini; i++) {
            lista[i] = malloc(sizeof(MasinaArgs));
            lista[i]->id = i + 1;
            lista[i]->sens = (rand() % 2 == 0) ? 'N' : 'S';
            lista[i]->greutate = (rand() % 3) + 1;
            lista[i]->delay_start_ms = i * 15;
            lista[i]->durata_ms = 50 + (rand() % 70);
        }
    }

    log_file = fopen(nume_log, "w");
    if (!log_file) {
        perror("Eroare la deschiderea fisierului de log");
        return 1;
    }

    mtx = CreateMutex(NULL, FALSE, NULL);
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t_start);

    HANDLE *threads = malloc((size_t)nr_masini * sizeof(HANDLE));
    for (int i = 0; i < nr_masini; i++) {
        threads[i] = CreateThread(NULL, 0, fir_masina, lista[i], 0, NULL);
    }

    WaitForMultipleObjects((DWORD)nr_masini, threads, TRUE, INFINITE);

    for (int i = 0; i < nr_masini; i++) {
        CloseHandle(threads[i]);
    }
    CloseHandle(mtx);

    fclose(log_file);
    free(threads);
    free(lista);

    printf("Gata (%s). Log salvat in %s\n", mod, nume_log);
    return 0;
}
