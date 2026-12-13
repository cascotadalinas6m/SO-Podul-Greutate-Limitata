# Podul cu greutate limitata

Implementare concurenta a problemei de sincronizare **Podul cu greutate limitata** in limbajul C, realizata pentru **Linux** (`pthread_mutex_t`, `pthread_cond_t`) si **Windows** (`CreateMutex`, `CreateEvent`), fara asteptare activa (*busy-waiting*).

## Parametrii variantei

* **Greutatea maxima admisa pe pod:** `W = 5` tone (vehiculele au greutatea `1`, `2` sau `3` tone).
* **Limita trecerilor din sens opus:** `K = 6` vehicule (regula f).
* **Limita depasirilor pe acelasi sens:** `P = 3` vehicule (regula g).
* **Vehicule cu regim prioritar:** ambulantele (`AMB`) au prioritate fata de vehiculele obisnuite (`NORM`) din ambele sensuri, respectand sensul unic si limita de greutate `W = 5` tone (regula h).

## Respectarea regulilor f), g) si compatibilitatea cu regula e)

In versiunea finala (`v2_final`), fiecare vehicul care solicita accesul (`REQ`) este introdus intr-o coada ordonata cronologic dupa momentul sosirii. Nodul fiecarui vehicul din coada pastreaza doua contoare actualizate la fiecare eveniment `ENTER`: `depasiri_opus` (cate vehicule din sens opus au intrat pe pod dupa `REQ`-ul sau) si `depasiri_sens` (cate vehicule din acelasi sens au intrat dupa `REQ`-ul sau).

* **Regula f) (`K = 6`):** Inainte ca un vehicul `NORM` sa intre pe pod, functia `poate_intra_v2` verifica daca in coada asteapta un vehicul din sens opus cu `depasiri_opus >= 6`. Cand pragul este atins, intrarile noi din sensul curent se opresc, podul se goleste, iar directia de circulatie se schimba in favoarea vehiculului blocat.
* **Regula g) (`P = 3`):** Daca pe pod se circula in acelasi sens si mai exista capacitate disponibila (de exemplu, pe pod sunt `3t`, asteapta o masina de `3t`, iar in spatele ei soseste una de `1t`), vehiculul mai usor poate depasi doar cat timp niciun vehicul sosit inaintea lui pe acelasi sens nu are `depasiri_sens >= 3`. La atingerea limitei de `3` depasiri, vehiculele sosite ulterior asteapta eliberarea greutatii necesare masinii blocate.
* **De ce nu contrazic regula e):** Regula e) impune ca un vehicul sa intre fara intarziere atunci cand podul are acelasi sens (sau este liber), greutatea incape in limita `W = 5` tone si nu exista alte restrictii active. Regulile f) si g) nu introduc asteptari artificiale: cat timp niciun vehicul din coada nu a atins pragurile `K = 6` sau `P = 3` (si nu asteapta o ambulanta), orice vehicul care incape intra imediat. Blocarea apare strict la atingerea pragurilor `K` sau `P`, fiind o conditie necesara pentru prevenirea infometarii (*starvation*), nu o intarziere nejustificata.

## Structura proiectului

```text
SO-Podul-Greutate-Limitata/
├── v1_fara_protectie/
│   ├── pod_v1_linux.c              # Versiunea 1 Linux (reguli de baza, fara anti-infometare)
│   ├── pod_v1_windows.c            # Versiunea 1 Windows (CreateMutex + CreateEvent)
│   ├── pod_v1_windows.exe          # Executabil Windows compilat static (MinGW)
│   ├── log_starvation_opusa.txt    # Scenariu demonstrativ: infometare din sens opus
│   └── log_starvation_greutate.txt # Scenariu demonstrativ: infometare pe acelasi sens (greutate)
├── v2_final/
│   ├── pod_linux.c                 # Versiunea 2 finala Linux (W=5, K=6, P=3, AMB)
│   ├── pod_windows.c               # Versiunea 2 finala Windows (W=5, K=6, P=3, AMB)
│   ├── pod_windows.exe             # Executabil Windows compilat static (MinGW)
│   ├── log_v2_linux_50fire.txt     # Executie finala Linux cu 50 de fire
│   └── log_v2_windows_50fire.txt   # Executie finala Windows cu 50 de fire
├── verifica_log.py                 # Script auxiliar de validare automata a fisierelor de log
└── README.md
```

## Formatul fisierului de log

Fiecare eveniment este scris pe o linie separata, in formatul:

```text
timestamp_us id_fir N|S greutate NORM|AMB REQ|ENTER|EXIT greutate_pe_pod
```

## Comenzi de compilare si rulare

### Linux (GCC / POSIX Threads)

```bash
# Versiunea 2 finala (genereaza log_v2_linux_50fire.txt)
cd v2_final
gcc -Wall -Wextra -O2 -pthread pod_linux.c -o pod_linux
./pod_linux

# Versiunea 1 demonstrativa (scenarii starvation: opusa / greutate)
cd ../v1_fara_protectie
gcc -Wall -Wextra -O2 -pthread pod_v1_linux.c -o pod_v1_linux
./pod_v1_linux opusa
./pod_v1_linux greutate
```

### Windows (cross-compilare din Linux cu MinGW si rulare in PowerShell)

```bash
# Compilare din Fedora in executabile Windows statice
cd v2_final
x86_64-w64-mingw32-gcc -Wall -Wextra -O2 pod_windows.c -o pod_windows.exe -static

cd ../v1_fara_protectie
x86_64-w64-mingw32-gcc -Wall -Wextra -O2 pod_v1_windows.c -o pod_v1_windows.exe -static
```

```powershell
# Rulare in Windows PowerShell
.\pod_windows.exe
.\pod_v1_windows.exe
```

### Validarea automata a fisierelor de log

```bash
python3 verifica_log.py v1_fara_protectie/*.txt v2_final/*.txt
```
