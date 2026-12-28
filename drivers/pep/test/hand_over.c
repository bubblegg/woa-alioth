#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "bus.h"
/* PC test of icb_hand_over (bus.c): memory votes before and after giving up the boot firmware's. Votes and requests as read on the phone (2026-12-19).
 * argv[1] = the phone's command database (physical 0x80860000, 128 KB, not included).
 * Compile with cl /DPEP_TARGET_8250=1, the include folders of QcPep8250.vcxproj, CmdDb\src\cmddb.c, ICB\8250\src\bus.c + bcm.c + bcm_nodes_gen.c and PEP\8250\src\resource_catalog.c */
static icb_bus_t bus; static int bad; static uint64_t unit[4], width[4];
#define MC 0x50000u
#define SH0 0x50004u
#define SH4 0x50014u
#define MM 0x5009cu
static uint32_t word(const char* m, const char* s, uint32_t addr, int sleep) { icb_command_t c[ICB_MAX_COMMANDS]; uint32_t n = 0, i; int ok = sleep ? icb_route_sleep_commands(&bus, m, s, c, ICB_MAX_COMMANDS, &n) : icb_route_commands(&bus, m, s, c, ICB_MAX_COMMANDS, &n); if (!ok) { printf("route %s %s refused\n", m, s); bad++; return 0; } for (i = 0; i < n; ++i) if (c[i].address == addr) return c[i].data; return 0; }
#define CPU "\\_SB.PEP0#CPUBW"
#define SCR "\\_SB.GPU0.PF0"
static uint32_t cpuw(uint32_t a) { return word("ICBID_MASTER_APPSS_PROC", "ICBID_SLAVE_EBI1", a, 0) & 0x3FFF; }
static uint32_t scrw(void) { return word("ICBID_MASTER_MDP0", "ICBID_SLAVE_MNOC_HF_MEM_NOC", MM, 0) & 0x3FFF; }
static double mhz(void) { return (double)cpuw(MC) * unit[0] / width[0] / 1e6; }
static void show(const char* t) { printf("%-30s memory %5.0f MHz  SH0 %5u  SH4 %5u  MM0 %5u\n", t, mhz(), cpuw(SH0), cpuw(SH4), scrw()); }
static void cpu(uint64_t kbps) { icb_set_client_vote(&bus, CPU, "ICBID_MASTER_APPSS_PROC", "ICBID_SLAVE_EBI1", 0, kbps * 1000); icb_set_client_active_only(&bus, CPU, "ICBID_MASTER_APPSS_PROC", "ICBID_SLAVE_EBI1", 1); }
static void scr(uint64_t ib, uint64_t ab) { icb_set_client_vote(&bus, SCR ".4", "ICBID_MASTER_MDP0", "ICBID_SLAVE_MNOC_HF_MEM_NOC", 0, ib); icb_set_client_vote(&bus, SCR ".4", "ICBID_MASTER_MNOC_HF_MEM_NOC", "ICBID_SLAVE_EBI1", 0, ib); icb_set_client_vote(&bus, SCR ".5", "ICBID_MASTER_MNOC_HF_MEM_NOC", "ICBID_SLAVE_EBI1", ab, 0); icb_set_client_vote(&bus, SCR ".2", "ICBID_MASTER_MDP0", "ICBID_SLAVE_EBI1", ab, 0); }
#define CHECK(c) do { if (!(c)) { printf("WRONG: %s\n", #c); bad++; } } while (0)
int main(int argc, char** argv) { static uint8_t db[131072]; static const uint32_t fw[][2] = { {MC, 0x21cbd8db}, {SH0, 0x213690c7}, {SH4, 0x210c8864}, {MM, 0x23f592b1}, {0x5007c, 0x20000008}, {0x50028, 0x213c44f1}, {0x50044, 0x213c44f1}, {0x50074, 0x20003fff} }; uint32_t saved[ICB_MAX_BCMS], i, k, sn = 0; FILE* f = fopen(argc > 1 ? argv[1] : "", "rb"); if (!f || fread(db, 1, sizeof db, f) != sizeof db) return 2; fclose(f);
    printf("BCMs %u\n", icb_bus_init(&bus, db, sizeof db)); bus.inherited_state = 1;
    for (i = 0; i < bus.bcm_cnt; ++i) for (k = 0; k < 8; ++k) if (bus.bcms[i].address == fw[k][0]) { if (k < 4) { unit[k] = bus.bcms[i].unit; width[k] = bus.bcms[i].width; printf("  %05x unit %u width %u firmware vote %u\n", fw[k][0], (unsigned)unit[k], (unsigned)width[k], fw[k][1] & 0x3FFF); } if (k == 5) sn = i; icb_set_inherited(&bus, i, fw[k][1]); }
    CHECK(unit[0] && unit[1] && unit[2] && unit[3]); if (bad) return bad;
    CHECK(!icb_hand_over_ready(&bus)); cpu(800000); CHECK(!icb_hand_over_ready(&bus)); scr(4400000000ull, 800000000ull); CHECK(icb_hand_over_ready(&bus));
    show("today, screen drawing"); scr(0, 0); show("today, picture still"); CHECK(cpuw(MC) == 6363); CHECK(!icb_hand_over_ready(&bus)); scr(4400000000ull, 800000000ull);
    icb_hand_over(&bus, saved); CHECK(!icb_hand_over_ready(&bus)); show("new, screen drawing"); CHECK(mhz() >= 1090); CHECK((double)scrw() * unit[3] / width[3] * 32 >= 4.75e9);
    cpu(8368000); show("new, processor at full speed"); CHECK(mhz() >= 2080); cpu(800000); scr(0, 0); show("new, picture still"); CHECK(mhz() < 300); CHECK(scrw() == 1);   /* 1 = keep-alive */
    CHECK(bus.inherited[sn] & 0x3FFF); CHECK(word("ICBID_MASTER_APPSS_PROC", "ICBID_SLAVE_EBI1", 0x5007c, 0) & 8);
    icb_hand_over_undo(&bus, saved); show("undone, picture still"); CHECK(cpuw(MC) == 6363 && cpuw(SH0) == 4295 && cpuw(SH4) == 2148 && scrw() == 4785); printf(bad ? "FAILED %d\n" : "all good\n", bad); return bad; }