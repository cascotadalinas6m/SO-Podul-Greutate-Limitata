#!/usr/bin/env python3
"""
Script auxiliar pentru validarea automata a fisierelor de log
(W = 5t, K = 6, P = 3, prioritate AMB).

Utilizare:
    python3 verifica_log.py v2_final/log_v2_linux_50fire.txt
"""

import sys

W_MAX = 5


def verifica_fisier(cale_fisier: str) -> bool:
    with open(cale_fisier, "r", encoding="utf-8") as f:
        linii = [linie.strip() for linie in f if linie.strip()]

    if not linii:
        print(f"[EROARE] {cale_fisier}: fisierul este gol.")
        return False

    stare_fir = {}       # id_fir -> 'REQ' | 'ENTER' | 'EXIT'
    info_fir = {}        # id_fir -> (sens, greutate, tip)
    pe_pod = {}          # id_fir -> (sens, greutate)
    in_asteptare = {}    # id_fir -> {'sens': ..., 'tip': ..., 'opus': 0, 'sens_cnt': 0}

    greutate_curenta = 0
    greutate_max_atinsa = 0
    ultimul_ts = -1
    nr_ambulante = 0
    max_opus_norm = 0
    max_sens_norm = 0
    erori = []

    for nr_linie, linie in enumerate(linii, start=1):
        parti = linie.split()
        if len(parti) != 7:
            erori.append(f"Linia {nr_linie}: format invalid (asteptat 7 coloane, gasit {len(parti)})")
            continue

        ts_str, id_str, sens, g_str, tip, eveniment, g_pod_str = parti
        try:
            ts = int(ts_str)
            id_fir = int(id_str)
            greutate = int(g_str)
            g_pod_log = int(g_pod_str)
        except ValueError:
            erori.append(f"Linia {nr_linie}: valori numerice invalide")
            continue

        if ts < ultimul_ts:
            erori.append(f"Linia {nr_linie}: timestamp nemonoton ({ts} < {ultimul_ts})")
        ultimul_ts = ts

        if sens not in ("N", "S") or greutate not in (1, 2, 3) or tip not in ("NORM", "AMB"):
            erori.append(f"Linia {nr_linie}: atribute masina invalide ({sens}, {greutate}, {tip})")
            continue

        if eveniment == "REQ":
            if id_fir in stare_fir:
                erori.append(f"Linia {nr_linie}: firul {id_fir} are REQ duplicat")
            stare_fir[id_fir] = "REQ"
            info_fir[id_fir] = (sens, greutate, tip)
            if tip == "AMB":
                nr_ambulante += 1
            in_asteptare[id_fir] = {"sens": sens, "tip": tip, "opus": 0, "sens_cnt": 0}
            if g_pod_log != greutate_curenta:
                erori.append(
                    f"Linia {nr_linie}: greutate_pe_pod la REQ este {g_pod_log}, dar pe pod sunt {greutate_curenta}t"
                )

        elif eveniment == "ENTER":
            if stare_fir.get(id_fir) != "REQ":
                erori.append(f"Linia {nr_linie}: firul {id_fir} face ENTER fara REQ anterior")
            if info_fir.get(id_fir) != (sens, greutate, tip):
                erori.append(f"Linia {nr_linie}: date inconsistente la ENTER pentru firul {id_fir}")

            stare_fir[id_fir] = "ENTER"
            date_asteptare = in_asteptare.pop(id_fir, None)
            if date_asteptare and date_asteptare["tip"] == "NORM":
                max_opus_norm = max(max_opus_norm, date_asteptare["opus"])
                max_sens_norm = max(max_sens_norm, date_asteptare["sens_cnt"])

            for alt_id, d in in_asteptare.items():
                if d["sens"] != sens:
                    d["opus"] += 1
                else:
                    d["sens_cnt"] += 1

            pe_pod[id_fir] = (sens, greutate)
            greutate_curenta += greutate
            greutate_max_atinsa = max(greutate_max_atinsa, greutate_curenta)

            sensuri_active = {s for s, _ in pe_pod.values()}
            if len(sensuri_active) > 1:
                erori.append(f"Linia {nr_linie}: coliziune sensuri pe pod ({sensuri_active})")
            if greutate_curenta > W_MAX:
                erori.append(f"Linia {nr_linie}: depasire greutate maxima ({greutate_curenta}t > {W_MAX}t)")
            if g_pod_log != greutate_curenta:
                erori.append(
                    f"Linia {nr_linie}: greutate_pe_pod la ENTER este {g_pod_log}, calculat {greutate_curenta}t"
                )

        elif eveniment == "EXIT":
            if stare_fir.get(id_fir) != "ENTER":
                erori.append(f"Linia {nr_linie}: firul {id_fir} face EXIT fara sa fie pe pod")
            stare_fir[id_fir] = "EXIT"
            pe_pod.pop(id_fir, None)
            greutate_curenta -= greutate

            if g_pod_log != greutate_curenta:
                erori.append(
                    f"Linia {nr_linie}: greutate_pe_pod la EXIT este {g_pod_log}, calculat {greutate_curenta}t"
                )
        else:
            erori.append(f"Linia {nr_linie}: eveniment necunoscut '{eveniment}'")

    for id_fir, st in stare_fir.items():
        if st != "EXIT":
            erori.append(f"Firul {id_fir} nu a finalizat traversarea (ultima stare: {st})")

    if pe_pod or greutate_curenta != 0:
        erori.append(f"La finalul log-ului au ramas vehicule pe pod (greutate: {greutate_curenta}t)")

    print(f"=== {cale_fisier} ===")
    print(
        f"Fire totale: {len(stare_fir)} (Ambulante: {nr_ambulante}) | "
        f"Greutate max pe pod: {greutate_max_atinsa}/{W_MAX}t | "
        f"Max treceri opus (NORM): {max_opus_norm} | Max depasiri sens (NORM): {max_sens_norm}"
    )
    if erori:
        for e in erori[:10]:
            print(f"  [EROARE] {e}")
        return False

    print("  [OK] Toate constrangerile structurale si de siguranta sunt respectate.\n")
    return True


if __name__ == "__main__":
    if len(sys.argv) < 2:
        print("Utilizare: python3 verifica_log.py <fisier_log_1> [fisier_log_2 ...]")
        sys.exit(1)

    totul_ok = all(verifica_fisier(cale) for cale in sys.argv[1:])
    sys.exit(0 if totul_ok else 1)
