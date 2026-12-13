#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

/* Parametrii exacti ai variantei 4,5* din tabel */
#define W_MAX 5   /* greutatea maxima admisa simultan pe pod (tone) */
#define K_MAX 6   /* max masini din sens opus care pot intra inaintea unei masini ce asteapta */
#define P_MAX 3   /* max masini din acelasi sens (venite dupa ea) care o pot depasi */

typedef struct {
    int id;
    char sens;          /* 'N' (nord -> sud) sau 'S' (sud -> nord) */
    int greutate;       /* 1, 2 sau 3 tone */
    int este_ambulanta; /* 1 pentru AMB, 0 pentru NORM */
    int delay_start_ms; /* dupa cat timp ajunge masina la pod */
    int durata_ms;      /* cat dureaza traversarea podului */
} MasinaArgs;

/*
 * Nod in lista masinilor care asteapta la pod (ordonata strict dupa momentul REQ).
 * Fiecare fir are propriul eveniment auto-reset (CreateEvent) pe care asteapta
 * fara busy-waiting pana este notificat la eliberarea podului.
 */
typedef struct Cerere {
    int id;
    char sens;
    int greutate;
    int este_ambulanta;
    int depasiri_opus;  /* cate masini din sens OPUS au intrat dupa REQ-ul meu (regula f) */
    int depasiri_sens;  /* cate masini din ACELASI sens au intrat dupa REQ-ul meu (regula g) */
    HANDLE ev_trezire;  /* eveniment Win32 (CreateEvent) asociat acestui fir */
    struct Cerere *prev;
    struct Cerere *next;
} Cerere;

/* Mecanismele de sincronizare obligatorii pe Windows (fara CRITICAL_SECTION / CONDITION_VARIABLE) */
static HANDLE mtx = NULL;

/* Starea curenta a podului (accesata mereu sub mutex) */
static int pe_pod = 0;
static int greutate_pe_pod = 0;
static char sens_curent = 0;

/* Capetele cozii de asteptare (ordonate cronologic dupa REQ) */
static Cerere *coada_head = NULL;
static Cerere *coada_tail = NULL;

static FILE *log_file = NULL;
static LARGE_INTEGER qpc_freq;
static LARGE_INTEGER qpc_start;

static long long get_timestamp_us(void) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return ((now.QuadPart - qpc_start.QuadPart) * 1000000LL) / qpc_freq.QuadPart;
}

/*
 * Scrie evenimentul in formatul cerut:
 * timestamp_us id_fir N|S greutate NORM|AMB REQ|ENTER|EXIT greutate_pe_pod
 */
static void scrie_log(int id, char sens, int greutate, int este_amb, const char *eveniment, int g_pod) {
    long long ts = get_timestamp_us();
    fprintf(log_file, "%lld %d %c %d %s %s %d\n",
            ts, id, sens, greutate, este_amb ? "AMB" : "NORM", eveniment, g_pod);
    fflush(log_file);
}

/* Adauga o masina la finalul cozii de asteptare (in ordinea REQ) */
static void adauga_in_coada(Cerere *c) {
    c->prev = coada_tail;
    c->next = NULL;
    if (coada_tail) {
        coada_tail->next = c;
    } else {
        coada_head = c;
    }
    coada_tail = c;
}

/* Scoate masina din coada de asteptare in momentul in care intra pe pod */
static void scoate_din_coada(Cerere *c) {
    if (c->prev) {
        c->prev->next = c->next;
    } else {
        coada_head = c->next;
    }
    if (c->next) {
        c->next->prev = c->prev;
    } else {
        coada_tail = c->prev;
    }
    c->prev = NULL;
    c->next = NULL;
}

/*
 * Verifica toate regulile (a, b, e, f, g, h) pentru masina 'c':
 * 1) Sens unic pe pod (regula a)
 * 2) Greutate totala <= W_MAX = 5t (regula b)
 * 3) Ambulantele au prioritate fata de masinile obisnuite din ambele sensuri (regula h)
 * 4) Protectie la infometare din sens opus: max K_MAX = 6 masini (regula f)
 * 5) Protectie la infometare pe acelasi sens: max P_MAX = 3 depasiri (regula g)
 * 6) Daca niciuna din restrictiile de mai sus nu se aplica, masina intra imediat (regula e)
 */
static int poate_intra_v2(const Cerere *c) {
    /* Regula a): nu intram daca pe pod se circula in sens opus */
    if (pe_pod > 0 && sens_curent != c->sens) {
        return 0;
    }

    /* Regula b): nu depasim capacitatea maxima W = 5 tone */
    if (greutate_pe_pod + c->greutate > W_MAX) {
        return 0;
    }

    /* Regula h): tratam prioritatea ambulantelor */
    if (c->este_ambulanta) {
        for (Cerere *it = coada_head; it != NULL && it != c; it = it->next) {
            if (it->este_ambulanta) {
                if (it->sens != c->sens) {
                    return 0;
                }
                if (greutate_pe_pod + it->greutate + c->greutate > W_MAX) {
                    return 0;
                }
            }
        }
        return 1;
    }

    /* Masina obisnuita (NORM) cedeaza trecerea oricarei ambulante care asteapta */
    for (Cerere *it = coada_head; it != NULL; it = it->next) {
        if (it->este_ambulanta) {
            return 0;
        }
    }

    /* Regula f): limita de K_MAX = 6 masini din sens opus */
    int vazut_c = 0;
    for (Cerere *it = coada_head; it != NULL; it = it->next) {
        if (it == c) {
            vazut_c = 1;
            continue;
        }
        if (it->sens != c->sens && it->depasiri_opus >= K_MAX) {
            if (!vazut_c || c->depasiri_opus < K_MAX) {
                return 0;
            }
        }
    }

    /* Regula g): limita de P_MAX = 3 depasiri pe acelasi sens */
    for (Cerere *it = coada_head; it != NULL && it != c; it = it->next) {
        if (it->sens == c->sens && it->depasiri_sens >= P_MAX) {
            return 0;
        }
    }

    /* Regula e): nicio restrictie nu blocheaza masina -> intra fara intarziere */
    return 1;
}

static DWORD WINAPI fir_masina(LPVOID arg) {
    MasinaArgs *m = (MasinaArgs *)arg;

    if (m->delay_start_ms > 0) {
        Sleep((DWORD)m->delay_start_ms);
    }

    WaitForSingleObject(mtx, INFINITE);

    /* 1. Masina cere accesul si intra in coada de asteptare */
    scrie_log(m->id, m->sens, m->greutate, m->este_ambulanta, "REQ", greutate_pe_pod);

    Cerere cerere = {
        .id = m->id,
        .sens = m->sens,
        .greutate = m->greutate,
        .este_ambulanta = m->este_ambulanta,
        .depasiri_opus = 0,
        .depasiri_sens = 0,
        .ev_trezire = CreateEvent(NULL, FALSE, FALSE, NULL),
        .prev = NULL,
        .next = NULL
    };
    adauga_in_coada(&cerere);

    /* 2. Asteptam pe evenimentul Win32 (fara busy-waiting) pana putem intra */
    while (!poate_intra_v2(&cerere)) {
        ReleaseMutex(mtx);
        WaitForSingleObject(cerere.ev_trezire, INFINITE);
        WaitForSingleObject(mtx, INFINITE);
    }

    /* 3. Masina a primit dreptul de intrare: actualizam coada si contoarele */
    scoate_din_coada(&cerere);
    CloseHandle(cerere.ev_trezire);

    for (Cerere *it = coada_head; it != NULL; it = it->next) {
        if (it->sens != cerere.sens) {
            it->depasiri_opus++;
        } else {
            it->depasiri_sens++;
        }
    }

    if (pe_pod == 0) {
        sens_curent = m->sens;
    }
    pe_pod++;
    greutate_pe_pod += m->greutate;
    scrie_log(m->id, m->sens, m->greutate, m->este_ambulanta, "ENTER", greutate_pe_pod);

    ReleaseMutex(mtx);

    /* 4. Traversarea podului (in afara mutex-ului) */
    if (m->durata_ms > 0) {
        Sleep((DWORD)m->durata_ms);
    }

    /* 5. Iesirea de pe pod */
    WaitForSingleObject(mtx, INFINITE);

    pe_pod--;
    greutate_pe_pod -= m->greutate;
    if (pe_pod == 0) {
        sens_curent = 0;
    }
    scrie_log(m->id, m->sens, m->greutate, m->este_ambulanta, "EXIT", greutate_pe_pod);

    /* Semnalizam toate firele din coada de asteptare sa isi re-evalueze conditia */
    for (Cerere *it = coada_head; it != NULL; it = it->next) {
        SetEvent(it->ev_trezire);
    }

    ReleaseMutex(mtx);

    free(m);
    return 0;
}

int main(int argc, char *argv[]) {
    /* Implicit rulam cu 50 de fire (cerinta cere cel putin 50 de fire aleatoare) */
    int nr_masini = (argc > 1) ? atoi(argv[1]) : 50;
    if (nr_masini < 50) {
        nr_masini = 50;
    }

    const char *nume_log = "log_v2_windows_50fire.txt";
    srand((unsigned int)time(NULL));

    mtx = CreateMutex(NULL, FALSE, NULL);
    if (!mtx) {
        fprintf(stderr, "Eroare la CreateMutex\n");
        return 1;
    }

    MasinaArgs **lista = malloc((size_t)nr_masini * sizeof(MasinaArgs *));
    for (int i = 0; i < nr_masini; i++) {
        lista[i] = malloc(sizeof(MasinaArgs));
        lista[i]->id = i + 1;
        lista[i]->sens = (rand() % 2 == 0) ? 'N' : 'S';
        lista[i]->greutate = (rand() % 3) + 1;
        /* ~15% dintre vehicule sunt ambulante (AMB) */
        lista[i]->este_ambulanta = (rand() % 100 < 15) ? 1 : 0;
        lista[i]->delay_start_ms = (i / 2) * 12 + (rand() % 10);
        lista[i]->durata_ms = 35 + (rand() % 55);
    }

    log_file = fopen(nume_log, "w");
    if (!log_file) {
        perror("Eroare la deschiderea fisierului de log");
        return 1;
    }

    QueryPerformanceFrequency(&qpc_freq);
    QueryPerformanceCounter(&qpc_start);

    HANDLE *threads = malloc((size_t)nr_masini * sizeof(HANDLE));
    for (int i = 0; i < nr_masini; i++) {
        threads[i] = CreateThread(NULL, 0, fir_masina, lista[i], 0, NULL);
    }

    for (int i = 0; i < nr_masini; i++) {
        WaitForSingleObject(threads[i], INFINITE);
        CloseHandle(threads[i]);
    }

    fclose(log_file);
    CloseHandle(mtx);
    free(threads);
    free(lista);

    printf("Gata (%d fire). Log salvat in %s\n", nr_masini, nume_log);
    return 0;
}
