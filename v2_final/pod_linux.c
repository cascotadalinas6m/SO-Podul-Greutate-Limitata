#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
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
 * Este alocat pe stiva fiecarui fir cat timp asteapta, deci nu avem pierderi de memorie
 * si putem numara exact cate masini au trecut inaintea fiecarei masini blocate.
 */
typedef struct Cerere {
    int id;
    char sens;
    int greutate;
    int este_ambulanta;
    int depasiri_opus;  /* cate masini din sens OPUS au intrat dupa REQ-ul meu (regula f) */
    int depasiri_sens;  /* cate masini din ACELASI sens au intrat dupa REQ-ul meu (regula g) */
    struct Cerere *prev;
    struct Cerere *next;
} Cerere;

/* Mecanismele de sincronizare obligatorii pe Linux pentru varianta 4,5* */
static pthread_mutex_t mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;

/* Starea curenta a podului (accesata mereu sub mutex) */
static int pe_pod = 0;
static int greutate_pe_pod = 0;
static char sens_curent = 0;

/* Capetele cozii de asteptare (ordonate cronologic dupa REQ) */
static Cerere *coada_head = NULL;
static Cerere *coada_tail = NULL;

static FILE *log_file = NULL;
static struct timespec t_start;

static void dormi_ms(int ms) {
    if (ms <= 0) return;
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

static long long get_timestamp_us(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    long long sec = (long long)(now.tv_sec - t_start.tv_sec);
    long long nsec = (long long)(now.tv_nsec - t_start.tv_nsec);
    return sec * 1000000LL + nsec / 1000LL;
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
        /*
         * O ambulanta are prioritate fata de orice masina NORM.
         * Cedeaza trecerea doar daca exista o alta ambulanta sosita inaintea ei
         * in sens opus (sau in acelasi sens daca nu incap amandoua simultan).
         */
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

    /* Daca 'c' este masina obisnuita (NORM), cedeaza trecerea oricarei ambulante care asteapta */
    for (Cerere *it = coada_head; it != NULL; it = it->next) {
        if (it->este_ambulanta) {
            return 0;
        }
    }

    /*
     * Regula f): verificam daca o masina din sens OPUS a atins deja limita K_MAX = 6.
     * Coada fiind ordonata dupa REQ, verificam masinile opuse sosite inaintea lui 'c'
     * (sau dupa 'c' doar daca 'c' insasi nu a atins deja K_MAX, evitand orice blocaj reciproc).
     */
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

    /*
     * Regula g): verificam daca o masina din ACELASI sens sosita inaintea lui 'c'
     * a fost deja depasita de P_MAX = 3 masini venite dupa ea.
     */
    for (Cerere *it = coada_head; it != NULL && it != c; it = it->next) {
        if (it->sens == c->sens && it->depasiri_sens >= P_MAX) {
            return 0;
        }
    }

    /*
     * Regula e): podul nu are sens opus, greutatea incape si nicio regula de prioritate
     * sau anti-infometare nu opreste masina -> intra fara intarziere.
     */
    return 1;
}

static void *fir_masina(void *arg) {
    MasinaArgs *m = (MasinaArgs *)arg;

    dormi_ms(m->delay_start_ms);

    pthread_mutex_lock(&mtx);

    /* 1. Masina cere accesul si intra in coada de asteptare */
    scrie_log(m->id, m->sens, m->greutate, m->este_ambulanta, "REQ", greutate_pe_pod);

    Cerere cerere = {
        .id = m->id,
        .sens = m->sens,
        .greutate = m->greutate,
        .este_ambulanta = m->este_ambulanta,
        .depasiri_opus = 0,
        .depasiri_sens = 0,
        .prev = NULL,
        .next = NULL
    };
    adauga_in_coada(&cerere);

    /* 2. Asteptam pe variabila de conditie (fara busy-waiting) pana putem intra */
    while (!poate_intra_v2(&cerere)) {
        pthread_cond_wait(&cond, &mtx);
    }

    /*
     * 3. Masina a primit dreptul de intrare:
     * O scoatem din coada si actualizam contoarele de depasiri pentru
     * toate masinile care au cerut accesul inaintea ei si inca asteapta.
     */
    scoate_din_coada(&cerere);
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

    pthread_mutex_unlock(&mtx);

    /* 4. Traversarea podului (in afara mutex-ului) */
    dormi_ms(m->durata_ms);

    /* 5. Iesirea de pe pod */
    pthread_mutex_lock(&mtx);

    pe_pod--;
    greutate_pe_pod -= m->greutate;
    if (pe_pod == 0) {
        sens_curent = 0;
    }
    scrie_log(m->id, m->sens, m->greutate, m->este_ambulanta, "EXIT", greutate_pe_pod);

    /* Trezim toate firele care asteapta pentru a-si re-evalua conditia */
    pthread_cond_broadcast(&cond);
    pthread_mutex_unlock(&mtx);

    free(m);
    return NULL;
}

int main(int argc, char *argv[]) {
    /* Implicit rulam cu 50 de fire (cerinta cere cel putin 50 de fire aleatoare) */
    int nr_masini = (argc > 1) ? atoi(argv[1]) : 50;
    if (nr_masini < 50) {
        nr_masini = 50;
    }

    const char *nume_log = "log_v2_linux_50fire.txt";
    srand((unsigned int)time(NULL));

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

    clock_gettime(CLOCK_MONOTONIC, &t_start);

    pthread_t *threads = malloc((size_t)nr_masini * sizeof(pthread_t));
    for (int i = 0; i < nr_masini; i++) {
        pthread_create(&threads[i], NULL, fir_masina, lista[i]);
    }

    for (int i = 0; i < nr_masini; i++) {
        pthread_join(threads[i], NULL);
    }

    fclose(log_file);
    free(threads);
    free(lista);

    printf("Gata (%d fire). Log salvat in %s\n", nr_masini, nume_log);
    return 0;
}
