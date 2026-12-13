import sys

W_MAX = 5

def verifica(nume_fisier):
    with open(nume_fisier, "r") as f:
        linii = [l.strip() for l in f if l.strip()]

    pe_pod = {}      # id -> (sens, greutate)
    stare = {}       # id -> REQ / ENTER / EXIT
    g_total = 0
    g_max = 0

    for idx, linie in enumerate(linii, 1):
        p = linie.split()
        if len(p) != 7:
            print(f"{nume_fisier}: eroare format la linia {idx}")
            return False

        _, id_str, sens, g_str, tip, ev, g_pod_str = p
        id_fir = int(id_str)
        g = int(g_str)
        g_pod = int(g_pod_str)

        if ev == "REQ":
            if id_fir in stare:
                print(f"{nume_fisier}: REQ duplicat pentru firul {id_fir} (linia {idx})")
                return False
            stare[id_fir] = "REQ"

        elif ev == "ENTER":
            if stare.get(id_fir) != "REQ":
                print(f"{nume_fisier}: ENTER fara REQ pentru firul {id_fir} (linia {idx})")
                return False
            stare[id_fir] = "ENTER"
            pe_pod[id_fir] = (sens, g)
            g_total += g
            if g_total > g_max:
                g_max = g_total

            sensuri = set(s for s, _ in pe_pod.values())
            if len(sensuri) > 1:
                print(f"{nume_fisier}: coliziune sensuri pe pod la linia {idx}!")
                return False
            if g_total > W_MAX:
                print(f"{nume_fisier}: depasire greutate ({g_total}t > {W_MAX}t) la linia {idx}!")
                return False

        elif ev == "EXIT":
            if stare.get(id_fir) != "ENTER":
                print(f"{nume_fisier}: EXIT fara ENTER pentru firul {id_fir} (linia {idx})")
                return False
            stare[id_fir] = "EXIT"
            del pe_pod[id_fir]
            g_total -= g

        if g_pod != g_total:
            print(f"{nume_fisier}: greutate gresita in log la linia {idx} (scris {g_pod}, real {g_total})")
            return False

    if pe_pod or g_total != 0:
        print(f"{nume_fisier}: au ramas masini pe pod la final!")
        return False

    for id_fir, st in stare.items():
        if st != "EXIT":
            print(f"{nume_fisier}: firul {id_fir} nu a iesit de pe pod!")
            return False

    print(f"{nume_fisier}: OK ({len(stare)} fire, greutate max {g_max}/{W_MAX}t)")
    return True

if len(sys.argv) < 2:
    print("Folosire: python3 verifica_log.py <fisier_log> ...")
    sys.exit(1)

for fisier in sys.argv[1:]:
    if not verifica(fisier):
        sys.exit(1)
