#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>

/* Greutatea maxima admisa simultan pe pod (in tone) pentru varianta 4,5* */
#define W_MAX 5

typedef struct {
    int id;
    char sens;          /* 'N' (nord -> sud) sau 'S' (sud -> nord) */
    int greutate;       /* 1, 2 sau 3 tone */
    int delay_start_ms; /* dupa cat timp de la pornirea programului ajunge masina la pod */
    int durata_ms;      /* cat dureaza efectiv traversarea podului */
} MasinaArgs;

/* Mecanismele de sincronizare cerute de varianta 4,5* pe Linux */
static pthread_mutex_t mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;

/* Starea curenta a podului (protejata mereu de mutex-ul mtx) */
static int pe_pod = 0;          /* cate masini sunt pe pod in acest moment */
static int greutate_pe_pod = 0; /* suma greutatilor masinilor aflate pe pod */
static char sens_curent = 0;    /* 'N', 'S' sau 0 daca podul este gol */

static FILE *log_file = NULL;
static struct timespec t_start;

/* Suspenda executia firului curent pentru un numar dat de milisecunde */
static void dormi_ms(int ms) {
    if (ms <= 0) return;
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

/* Calculeaza timpul scurs de la start in microsecunde, folosind ceas monotonic */
static long long get_timestamp_us(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    long long sec = (long long)(now.tv_sec - t_start.tv_sec);
    long long nsec = (long long)(now.tv_nsec - t_start.tv_nsec);
    return sec * 1000000LL + nsec / 1000LL;
}

/*
 * Scrie o linie in fisierul de log in formatul exact din enunt:
 * timestamp_us id_fir N|S greutate NORM|AMB REQ|ENTER|EXIT greutate_pe_pod
 * Functia este apelata mereu sub protectia mutex-ului, ca evenimentele
 * sa apara in log in ordinea exacta in care s-a schimbat starea podului.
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
 * Nu verificam daca asteapta masini din sens opus sau masini mai grele.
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

static void *fir_masina(void *arg) {
    MasinaArgs *m = (MasinaArgs *)arg;

    /* Simulam sosirea treptata a masinilor la pod */
    dormi_ms(m->delay_start_ms);

    pthread_mutex_lock(&mtx);

    /* 1. Masina ajunge la pod si cere accesul */
    scrie_log(m->id, m->sens, m->greutate, "REQ", greutate_pe_pod);

    /*
     * 2. Asteptam pana cand conditia de intrare devine adevarata.
     * Folosim 'while' (nu 'if') pentru a re-verifica conditia dupa fiecare
     * trezire, deoarece alt fir poate ocupa locurile intre timp sau pot
     * aparea treziri false (spurious wakeups).
     */
    while (!poate_intra(m->sens, m->greutate)) {
        pthread_cond_wait(&cond, &mtx);
    }

    /* 3. Masina a primit accesul si intra pe pod */
    if (pe_pod == 0) {
        sens_curent = m->sens;
    }
    pe_pod++;
    greutate_pe_pod += m->greutate;
    scrie_log(m->id, m->sens, m->greutate, "ENTER", greutate_pe_pod);

    pthread_mutex_unlock(&mtx);

    /* 4. Traverseaza podul un timp finit (in afara mutex-ului, ca sa mearga in paralel) */
    dormi_ms(m->durata_ms);

    /* 5. Masina iese de pe pod si elibereaza greutatea ocupata */
    pthread_mutex_lock(&mtx);

    pe_pod--;
    greutate_pe_pod -= m->greutate;
    if (pe_pod == 0) {
        sens_curent = 0; /* podul a ramas complet liber */
    }
    scrie_log(m->id, m->sens, m->greutate, "EXIT", greutate_pe_pod);

    /* Trezim toate firele care asteapta pentru a-si re-evalua conditia de intrare */
    pthread_cond_broadcast(&cond);
    pthread_mutex_unlock(&mtx);

    free(m);
    return NULL;
}

int main(int argc, char *argv[]) {
    const char *mod = (argc > 1) ? argv[1] : "random";
    const char *nume_log = "log_v1.txt";

    int nr_masini = 20;
    MasinaArgs **lista = NULL;

    if (strcmp(mod, "opusa") == 0) {
        /*
         * Scenariul 1: O masina din sensul S asteapta la nesfarsit din cauza
         * unui flux continuu de masini din sensul opus N.
         */
        nume_log = "log_starvation_opusa.txt";
        nr_masini = 14;
        lista = malloc((size_t)nr_masini * sizeof(MasinaArgs *));

        /* Masina 1 intra prima pe sensul N */
        lista[0] = malloc(sizeof(MasinaArgs));
        *lista[0] = (MasinaArgs){1, 'N', 2, 0, 120};

        /* Masina 2 vine din sens opus (S) la 20ms si ramane blocata */
        lista[1] = malloc(sizeof(MasinaArgs));
        *lista[1] = (MasinaArgs){2, 'S', 1, 20, 80};

        /* Masinile 3..14 vin continuu din N la fiecare 35ms si tin podul ocupat pe N */
        for (int i = 2; i < nr_masini; i++) {
            lista[i] = malloc(sizeof(MasinaArgs));
            *lista[i] = (MasinaArgs){i + 1, 'N', 2, 35 * (i - 1), 110};
        }
    } else if (strcmp(mod, "greutate") == 0) {
        /*
         * Scenariul 2: O masina grea (3t) asteapta pe sensul N, fiind depasita
         * in mod repetat de masini usoare (1t) venite dupa ea pe acelasi sens.
         */
        nume_log = "log_starvation_greutate.txt";
        nr_masini = 11;
        lista = malloc((size_t)nr_masini * sizeof(MasinaArgs *));

        /* Masinile 1 (1t) si 2 (2t) ocupa impreuna 3 tone pe sensul N timp de 300ms */
        lista[0] = malloc(sizeof(MasinaArgs));
        *lista[0] = (MasinaArgs){1, 'N', 1, 0, 300};

        lista[1] = malloc(sizeof(MasinaArgs));
        *lista[1] = (MasinaArgs){2, 'N', 2, 10, 300};

        /* Masina 3 (3t - grea) ajunge la 25ms, dar nu incape (3 + 3 > 5) */
        lista[2] = malloc(sizeof(MasinaArgs));
        *lista[2] = (MasinaArgs){3, 'N', 3, 25, 100};

        /* Masinile 4..11 (1t - usoare) vin din 30 in 30ms; fiecare incape (3 + 1 <= 5) si o depaseste */
        for (int i = 3; i < nr_masini; i++) {
            lista[i] = malloc(sizeof(MasinaArgs));
            *lista[i] = (MasinaArgs){i + 1, 'N', 1, 40 + (i - 3) * 30, 65};
        }
    } else {
        /* Mod implicit: 30 de masini cu sensuri si greutati aleatoare */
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

    printf("Gata (%s). Log salvat in %s\n", mod, nume_log);
    return 0;
}
