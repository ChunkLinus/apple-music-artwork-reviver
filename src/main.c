#define WIN32_LEAN_AND_MEAN
#include "db.h"
#include "diagnostics.h"
#include "platform_win.h"
#include "sqlite_shim.h"

#include <windows.h>

#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void format_human_size(uint64_t bytes, char *buf, size_t buf_len) {
    const char *units[] = { "B", "KB", "MB", "GB" };
    double val = (double)bytes;
    int u = 0;
    while (val >= 1024.0 && u < 3) {
        val /= 1024.0;
        u++;
    }
    if (u == 0) {
        snprintf(buf, buf_len, "%llu B", (unsigned long long)bytes);
    } else {
        snprintf(buf, buf_len, "%.1f %s", val, units[u]);
    }
}

static void print_json_escaped(FILE *fp, const char *s) {
    fputc('"', fp);
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; p++) {
            switch (*p) {
                case '"':  fputs("\\\"", fp); break;
                case '\\': fputs("\\\\", fp); break;
                case '\b': fputs("\\b", fp);  break;
                case '\f': fputs("\\f", fp);  break;
                case '\n': fputs("\\n", fp);  break;
                case '\r': fputs("\\r", fp);  break;
                case '\t': fputs("\\t", fp);  break;
                default:
                    if (*p < 0x20) {
                        fprintf(fp, "\\u%04x", (unsigned int)*p);
                    } else {
                        fputc((int)*p, fp);
                    }
                    break;
            }
        }
    }
    fputc('"', fp);
}

static void print_banner(const char *title) {
    puts("==============================================================");
    printf("  %s\n", title);
    puts("==============================================================");
}

static void print_stats(const AmLibraryStats *st) {
    int64_t orphan_dead = st->orphan_in_progress + st->orphan_error;
    char sz[64];
    format_human_size(st->disk_size_bytes, sz, sizeof(sz));

    printf("Database       : %s\n", st->db_path);
    printf("Integrity      : %s\n", st->integrity_check);
    printf(
        "Cached (1)     : %lld (referenced: %lld, unreferenced: %lld)\n",
        (long long)st->cached_total,
        (long long)st->cached_referenced,
        (long long)st->cached_orphaned
    );
    printf("InProgress (2) : %lld (referenced)\n", (long long)st->ref_in_progress);
    printf(
        "Error (5)      : %lld (deadlocked; affects %lld / %lld tracks)\n",
        (long long)st->ref_error,
        (long long)st->affected_tracks_error,
        (long long)st->total_track_mappings
    );
    printf(
        "Orphan dead    : %lld (InProgress: %lld, Error: %lld)\n",
        (long long)orphan_dead,
        (long long)st->orphan_in_progress,
        (long long)st->orphan_error
    );
    if (st->ref_missing > 0 || st->ref_groomable > 0) {
        printf(
            "Other statuses : Missing(3)=%lld, Groomable(4)=%lld\n",
            (long long)st->ref_missing,
            (long long)st->ref_groomable
        );
    }
    if (st->error_by_loc_count > 0) {
        printf("Error sources  : ");
        for (size_t i = 0; i < st->error_by_loc_count; i++) {
            char tmp[32];
            const char *name = am_location_type_name(st->error_by_loc[i].location_type, tmp, sizeof(tmp));
            if (i > 0) printf(", ");
            printf("%s=%lld", name, (long long)st->error_by_loc[i].count);
        }
        putchar('\n');
    }
    if (st->disk_file_count > 0 || st->disk_size_bytes > 0) {
        printf("Disk cache     : %llu files (%s)\n", (unsigned long long)st->disk_file_count, sz);
    }
}

static void print_diag_json(const AmDiagReport *r) {
    const AmLibraryStats *st = &r->stats;
    int64_t orphan_dead = st->orphan_in_progress + st->orphan_error;
    int needs_repair = (st->ref_error > 0) || (orphan_dead > 0);

    puts("{");
    puts("  \"stats\": {");
    fputs("    \"db_path\": ", stdout); print_json_escaped(stdout, st->db_path); puts(",");
    printf("    \"cached_total\": %lld,\n", (long long)st->cached_total);
    printf("    \"cached_referenced\": %lld,\n", (long long)st->cached_referenced);
    printf("    \"cached_orphaned\": %lld,\n", (long long)st->cached_orphaned);
    printf("    \"ref_in_progress\": %lld,\n", (long long)st->ref_in_progress);
    printf("    \"ref_missing\": %lld,\n", (long long)st->ref_missing);
    printf("    \"ref_groomable\": %lld,\n", (long long)st->ref_groomable);
    printf("    \"ref_error\": %lld,\n", (long long)st->ref_error);
    printf("    \"orphan_in_progress\": %lld,\n", (long long)st->orphan_in_progress);
    printf("    \"orphan_error\": %lld,\n", (long long)st->orphan_error);
    printf("    \"orphan_dead\": %lld,\n", (long long)orphan_dead);
    printf("    \"needs_repair\": %s,\n", needs_repair ? "true" : "false");
    printf("    \"total_track_mappings\": %lld,\n", (long long)st->total_track_mappings);
    printf("    \"affected_tracks_error\": %lld,\n", (long long)st->affected_tracks_error);
    fputs("    \"error_by_location_type\": {", stdout);
    for (size_t i = 0; i < st->error_by_loc_count; i++) {
        char tmp[32];
        const char *name = am_location_type_name(st->error_by_loc[i].location_type, tmp, sizeof(tmp));
        if (i > 0) fputs(", ", stdout);
        print_json_escaped(stdout, name);
        printf(": %lld", (long long)st->error_by_loc[i].count);
    }
    puts("},");
    printf("    \"disk_file_count\": %llu,\n", (unsigned long long)st->disk_file_count);
    printf("    \"disk_size_bytes\": %llu,\n", (unsigned long long)st->disk_size_bytes);
    fputs("    \"integrity_check\": ", stdout); print_json_escaped(stdout, st->integrity_check); puts("");
    puts("  },");

    puts("  \"dns_checks\": [");
    for (size_t i = 0; i < r->dns_count; i++) {
        const AmDnsResult *d = &r->dns_checks[i];
        puts("    {");
        fputs("      \"domain\": ", stdout); print_json_escaped(stdout, d->domain); puts(",");
        fputs("      \"addresses\": [", stdout);
        for (size_t j = 0; j < d->addr_count; j++) {
            if (j > 0) fputs(", ", stdout);
            print_json_escaped(stdout, d->addresses[j]);
        }
        puts("],");
        printf("      \"is_fake_ip\": %s,\n", d->is_fake_ip ? "true" : "false");
        fputs("      \"error\": ", stdout);
        if (d->error[0]) print_json_escaped(stdout, d->error);
        else fputs("null", stdout);
        putchar('\n');
        printf("    }%s\n", (i + 1 < r->dns_count) ? "," : "");
    }
    puts("  ],");

    fputs("  \"uwp_loopback_exempt\": ", stdout);
    if (!r->uwp_checked || r->uwp_exempt < 0) fputs("null", stdout);
    else fputs(r->uwp_exempt ? "true" : "false", stdout);
    puts(",");
    fputs("  \"uwp_loopback_detail\": ", stdout);
    print_json_escaped(stdout, r->uwp_checked ? r->uwp_detail : "Skipped.");
    puts(",");

    puts("  \"url_probes\": [");
    for (size_t i = 0; i < r->url_probe_count; i++) {
        const AmUrlProbe *p = &r->url_probes[i];
        puts("    {");
        if (p->status_code > 0) printf("      \"status_code\": %d,\n", p->status_code);
        else puts("      \"status_code\": null,");
        fputs("      \"content_type\": ", stdout);
        if (p->content_type[0]) print_json_escaped(stdout, p->content_type);
        else fputs("null", stdout);
        puts(",");
        printf("      \"ok\": %s,\n", p->ok ? "true" : "false");
        fputs("      \"error\": ", stdout);
        if (p->error[0]) print_json_escaped(stdout, p->error);
        else fputs("null", stdout);
        putchar('\n');
        printf("    }%s\n", (i + 1 < r->url_probe_count) ? "," : "");
    }
    puts("  ],");

    puts("  \"recommendations\": [");
    for (size_t i = 0; i < r->rec_count; i++) {
        fputs("    ", stdout);
        print_json_escaped(stdout, r->recommendations[i]);
        printf("%s\n", (i + 1 < r->rec_count) ? "," : "");
    }
    puts("  ]");
    puts("}");
}

static void print_diag_text(const AmDiagReport *r) {
    char title[128];
    snprintf(title, sizeof(title), "Apple Music Artwork Reviver v%s - Diagnostics (Read-Only)", AM_VERSION);
    print_banner(title);
    print_stats(&r->stats);

    if (r->dns_count > 0) {
        puts("\n[Network / DNS]");
        for (size_t i = 0; i < r->dns_count; i++) {
            const AmDnsResult *d = &r->dns_checks[i];
            if (d->error[0]) {
                printf("  %-24s ERROR: %s\n", d->domain, d->error);
            } else {
                printf("  %-24s ", d->domain);
                for (size_t j = 0; j < d->addr_count; j++) {
                    if (j > 0) fputs(", ", stdout);
                    fputs(d->addresses[j], stdout);
                }
                printf(" [%s]\n", d->is_fake_ip ? "WARNING: FAKE-IP!" : "OK");
            }
        }
    }

    if (r->uwp_checked) {
        puts("\n[UWP Loopback Exemption]");
        if (r->uwp_exempt == 1) printf("  Enabled  : %s\n", r->uwp_detail);
        else if (r->uwp_exempt == 0) printf("  Disabled : %s\n", r->uwp_detail);
        else printf("  Unknown  : %s\n", r->uwp_detail);
    }

    if (r->url_probe_count > 0) {
        size_t ok_cnt = 0;
        for (size_t i = 0; i < r->url_probe_count; i++) {
            if (r->url_probes[i].ok) ok_cnt++;
        }
        printf("\n[CDN Reachability Spot-Check] %zu/%zu reachable (HTTP 2xx)\n", ok_cnt, r->url_probe_count);
        for (size_t i = 0; i < r->url_probe_count; i++) {
            const AmUrlProbe *p = &r->url_probes[i];
            if (p->ok) {
                printf("  #%zu: HTTP %d (%s)\n", i + 1, p->status_code, p->content_type[0] ? p->content_type : "unknown");
            } else if (p->status_code > 0) {
                printf("  #%zu: FAILED (HTTP %d)\n", i + 1, p->status_code);
            } else {
                printf("  #%zu: FAILED (%s)\n", i + 1, p->error);
            }
        }
    }

    puts("\n[Summary]");
    if (r->rec_count == 0) {
        puts("  Healthy! No deadlocked artwork, orphan errors, or Fake-IP warnings found.");
    } else {
        for (size_t i = 0; i < r->rec_count; i++) {
            printf("  %zu. %s\n", i + 1, r->recommendations[i]);
        }
    }
}

static void monitor_recovery(const char *db_path, int64_t start_cached, int64_t pending, int max_seconds) {
    if (max_seconds <= 0) {
        printf("\n[4/4] Skipping recovery monitor (--monitor-seconds 0). Pending items: %lld\n", (long long)pending);
        return;
    }

    printf("\n[4/4] Monitoring recovery of %lld artwork item(s) (up to %ds)...\n", (long long)pending, max_seconds);
    int64_t last_cached = start_cached;
    int64_t last_in_progress = pending;
    int64_t last_ref_error = 0;
    int started_progress = 0;
    int idle_rounds = 0;
    int elapsed = 0;
    /* Apple Music WinUI cold start often takes 8-12s before downloading starts. */
    const int cold_boot_grace_s = 15;

    while (elapsed < max_seconds) {
        int step = (max_seconds - elapsed < 5) ? (max_seconds - elapsed) : 5;
        am_sleep_ms((unsigned int)step * 1000U);
        elapsed += step;

        AmLibraryStats now;
        char err[256] = {0};
        if (am_db_query_stats(db_path, 0, 5000, &now, err, sizeof(err)) != 0) {
            printf("      [+%2ds] Database busy, retrying (%s)\n", elapsed, err);
            continue;
        }
        int64_t delta = now.cached_total - start_cached;
        last_ref_error = now.ref_error;
        printf(
            "      [+%2ds] Cached: %lld (%+lld) | InProgress: %lld | Error: %lld | Disk files: %llu\n",
            elapsed,
            (long long)now.cached_total,
            (long long)delta,
            (long long)now.ref_in_progress,
            (long long)now.ref_error,
            (unsigned long long)now.disk_file_count
        );
        if (now.ref_in_progress == 0) {
            last_in_progress = 0;
            break;
        }
        if (now.cached_total != last_cached || now.ref_in_progress != last_in_progress) {
            started_progress = 1;
            idle_rounds = 0;
            last_cached = now.cached_total;
            last_in_progress = now.ref_in_progress;
        } else if (started_progress || elapsed >= cold_boot_grace_s) {
            idle_rounds++;
            if (idle_rounds >= 2) break;
        }
    }

    if (last_ref_error > 0) {
        printf(
            "\n[Warning] %lld artwork item(s) relapsed to Error (status=5).\n"
            "          Run 'am-artwork-reviver diagnose' to verify DNS Fake-IP and UWP loopback settings.\n",
            (long long)last_ref_error
        );
    } else if (last_in_progress == 0) {
        puts("\nDone! Switch back to Apple Music to verify your restored album artwork.");
    } else {
        printf(
            "\nDone monitoring (%lld item(s) still downloading in Apple Music). Switch back to Apple Music to verify.\n",
            (long long)last_in_progress
        );
    }
}

static void print_usage(void) {
    printf(
        "Apple Music Artwork Reviver v%s (pure C, zero-dependency Windows binary)\n"
        "\n"
        "Usage:\n"
        "  am-artwork-reviver [command] [options]\n"
        "\n"
        "Commands:\n"
        "  diagnose              Read-only health, Fake-IP DNS, UWP & CDN check\n"
        "  repair                Back up DB, unlock status=5, clean dead orphans (default)\n"
        "  backups               List existing artwork.sqlite backups\n"
        "  restore               Restore a previous backup safely\n"
        "\n"
        "Options:\n"
        "  --db <path>           Path to artwork.sqlite (auto-detected by default)\n"
        "  --dry-run             Inspect only; make no changes\n"
        "  --no-launch           Do not launch Apple Music after repair\n"
        "  --no-stop             Do not stop running Apple Music processes\n"
        "  --no-clean-orphans    Keep unreferenced dead rows (status IN 2, 5)\n"
        "  --keep-backups <N>    Number of rotating backups to keep (default: 3; 0 = keep all)\n"
        "  --monitor-seconds <S> Seconds to monitor recovery (default: 30)\n"
        "  --check-urls <N>      Spot-check N direct CDN URLs (diagnose)\n"
        "  --no-network          Skip DNS and UWP checks (diagnose)\n"
        "  --skip-integrity      Skip PRAGMA integrity_check (diagnose)\n"
        "  --file <path>         Specific backup path (restore; default: newest)\n"
        "  --json                Output machine-readable JSON (diagnose, backups)\n"
        "  -h, --help            Show this help message\n"
        "  -V, --version         Show version and SQLite runtime info\n",
        AM_VERSION
    );
}

static int parse_int_arg(const char *s, int min_val, int *out) {
    if (!s || *s == '\0' || isspace((unsigned char)*s)) {
        return -1;
    }
    char *end = NULL;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (errno != 0 || !end || *end != '\0' || v < min_val || v > 100000) {
        return -1;
    }
    *out = (int)v;
    return 0;
}

static int run_cli(int argc, char **argv) {
    const char *cmd = "repair";
    const char *db_opt = NULL;
    const char *file_opt = NULL;
    int dry_run = 0;
    int no_launch = 0;
    int no_stop = 0;
    int no_clean_orphans = 0;
    int keep_backups = 3;
    int monitor_seconds = 30;
    int check_urls = 0;
    int no_network = 0;
    int skip_integrity = 0;
    int json_out = 0;

    int i = 1;
    if (i < argc && argv[i][0] != '-') {
        if (strcmp(argv[i], "diagnose") == 0 ||
            strcmp(argv[i], "repair") == 0 ||
            strcmp(argv[i], "backups") == 0 ||
            strcmp(argv[i], "restore") == 0) {
            cmd = argv[i++];
        } else {
            fprintf(stderr, "[Error] Unknown command: %s\n\n", argv[i]);
            print_usage();
            return 1;
        }
    }

    while (i < argc) {
        const char *a = argv[i++];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            print_usage();
            return 0;
        } else if (strcmp(a, "-V") == 0 || strcmp(a, "--version") == 0) {
            char err[256] = {0};
            const AmSqliteApi *sq = am_sqlite_get(err, sizeof(err));
            printf("am-artwork-reviver %s (winsqlite3 %s)\n", AM_VERSION, sq ? sq->libversion() : "unavailable");
            return 0;
        } else if (strcmp(a, "--db") == 0 && i < argc) {
            db_opt = argv[i++];
        } else if (strcmp(a, "--file") == 0 && i < argc) {
            file_opt = argv[i++];
        } else if (strcmp(a, "--dry-run") == 0) {
            dry_run = 1;
        } else if (strcmp(a, "--no-launch") == 0) {
            no_launch = 1;
        } else if (strcmp(a, "--no-stop") == 0) {
            no_stop = 1;
        } else if (strcmp(a, "--no-clean-orphans") == 0) {
            no_clean_orphans = 1;
        } else if (strcmp(a, "--no-network") == 0) {
            no_network = 1;
        } else if (strcmp(a, "--skip-integrity") == 0) {
            skip_integrity = 1;
        } else if (strcmp(a, "--json") == 0) {
            json_out = 1;
        } else if (strcmp(a, "--keep-backups") == 0 && i < argc) {
            if (parse_int_arg(argv[i++], 0, &keep_backups) != 0) {
                fprintf(stderr, "[Error] Invalid --keep-backups value.\n");
                return 1;
            }
        } else if (strcmp(a, "--monitor-seconds") == 0 && i < argc) {
            if (parse_int_arg(argv[i++], 0, &monitor_seconds) != 0) {
                fprintf(stderr, "[Error] Invalid --monitor-seconds value.\n");
                return 1;
            }
        } else if (strcmp(a, "--check-urls") == 0 && i < argc) {
            if (parse_int_arg(argv[i++], 0, &check_urls) != 0) {
                fprintf(stderr, "[Error] Invalid --check-urls value.\n");
                return 1;
            }
        } else {
            fprintf(stderr, "[Error] Unknown or incomplete option: %s\n", a);
            return 1;
        }
    }

    if (json_out && strcmp(cmd, "diagnose") != 0 && strcmp(cmd, "backups") != 0) {
        fprintf(stderr, "[Error] --json is only supported for 'diagnose' and 'backups' commands.\n");
        return 1;
    }

    char *owned_db = NULL;
    const char *db_path = db_opt;
    if (!db_path) {
        owned_db = am_find_default_db_path();
        db_path = owned_db;
    }
    if (!db_path || db_path[0] == '\0') {
        fprintf(stderr, "[Error] Could not locate artwork.sqlite automatically. Pass --db <path>.\n");
        free(owned_db);
        return 1;
    }

    char err[512] = {0};
    int exit_code = 0;

    if (strcmp(cmd, "diagnose") == 0) {
        AmDiagReport report;
        if (am_run_diagnostics(db_path, !skip_integrity, !no_network, (size_t)check_urls, &report, err, sizeof(err)) != 0) {
            fprintf(stderr, "[Error] %s\n", err);
            exit_code = 1;
        } else {
            if (json_out) print_diag_json(&report);
            else print_diag_text(&report);
            am_diag_free(&report);
        }
    } else if (strcmp(cmd, "repair") == 0) {
        char title[128];
        snprintf(title, sizeof(title), "Apple Music Artwork Reviver v%s", AM_VERSION);
        print_banner(title);

        AmLibraryStats before;
        if (am_db_query_stats(db_path, 0, 5000, &before, err, sizeof(err)) != 0) {
            fprintf(stderr, "\n[Error] %s\n", err);
            free(owned_db);
            return 1;
        }
        print_stats(&before);

        if (dry_run) {
            puts("\n[Dry-Run] Read-only inspection succeeded. No processes stopped and no files modified.");
            free(owned_db);
            return 0;
        }

        int clean_orphans = !no_clean_orphans;
        int64_t orphan_dead = before.orphan_in_progress + before.orphan_error;
        int needs_write = (before.ref_error > 0) || (clean_orphans && orphan_dead > 0);
        int64_t pending = before.ref_in_progress;

        if (!needs_write && pending == 0) {
            puts("\n[OK] All referenced library artwork is already cached. Nothing to repair!");
            free(owned_db);
            return 0;
        }

        if (needs_write) {
            if (!no_stop) {
                puts("\n[1/4] Stopping Apple Music and AMPLibraryAgent safely...");
                am_stop_apple_music(1500, 1200);
            } else {
                puts("\n[1/4] Skipping process stop.");
            }

            puts("[2/4] Backing up artwork.sqlite (+ WAL/SHM) and repairing statuses...");
            AmRepairResult res;
            if (am_db_repair(db_path, clean_orphans, keep_backups, 1, 10000, &res, err, sizeof(err)) != 0) {
                fprintf(stderr, "\n[Error] %s\n", err);
                free(owned_db);
                return 1;
            }
            printf("      Backup path       : %s\n", res.backup_path);
            printf(
                "[3/4] Unlocked status=5 : %d | Cleaned orphans: %d (sources: %d) | Integrity: %s\n",
                res.reset_error_count,
                res.cleaned_orphan_count,
                res.cleaned_source_count,
                res.integrity_check
            );
            pending = res.pending_download_count;
        }

        if (pending == 0) {
            puts("[4/4] Orphan cleanup complete. No pending artwork downloads remain.");
        } else if (no_launch) {
            printf("[4/4] Skipping Apple Music launch. Pending items ready on next launch: %lld\n", (long long)pending);
        } else {
            AmLibraryStats after;
            int64_t start_cached = before.cached_total;
            if (am_db_query_stats(db_path, 0, 5000, &after, err, sizeof(err)) == 0) {
                start_cached = after.cached_total;
            }
            if (am_launch_apple_music(NULL) != 0) {
                fprintf(
                    stderr,
                    "\n[Error] Failed to launch Apple Music automatically. "
                    "Please open Apple Music manually to resume downloading %lld artwork item(s).\n",
                    (long long)pending
                );
                exit_code = 1;
            } else {
                monitor_recovery(db_path, start_cached, pending, monitor_seconds);
            }
        }
    } else if (strcmp(cmd, "backups") == 0) {
        AmBackupList list;
        if (am_db_list_backups(db_path, &list, err, sizeof(err)) != 0) {
            fprintf(stderr, "[Error] %s\n", err);
            exit_code = 1;
        } else if (json_out) {
            puts("[");
            for (size_t k = 0; k < list.count; k++) {
                puts("  {");
                fputs("    \"path\": ", stdout); print_json_escaped(stdout, list.items[k].path); puts(",");
                printf("    \"size_bytes\": %llu,\n", (unsigned long long)list.items[k].size_bytes);
                printf("    \"mtime\": %lld\n", (long long)list.items[k].mtime);
                printf("  }%s\n", (k + 1 < list.count) ? "," : "");
            }
            puts("]");
            am_db_free_backup_list(&list);
        } else {
            char title[128];
            snprintf(title, sizeof(title), "Artwork Database Backups (%zu)", list.count);
            print_banner(title);
            if (list.count == 0) {
                printf("No backups found for: %s\n", db_path);
            } else {
                for (size_t k = 0; k < list.count; k++) {
                    char sz[64];
                    char tbuf[64] = "unknown";
                    format_human_size(list.items[k].size_bytes, sz, sizeof(sz));
                    time_t tt = (time_t)list.items[k].mtime;
                    struct tm *lt = localtime(&tt);
                    if (lt) strftime(tbuf, sizeof(tbuf), "%Y-%m-%d %H:%M:%S", lt);
                    const char *name = strrchr(list.items[k].path, '\\');
                    name = name ? name + 1 : list.items[k].path;
                    printf("  %zu. %s  (%s, %s)\n", k + 1, name, sz, tbuf);
                }
            }
            am_db_free_backup_list(&list);
        }
    } else if (strcmp(cmd, "restore") == 0) {
        char chosen[1024] = {0};
        if (file_opt) {
            snprintf(chosen, sizeof(chosen), "%s", file_opt);
        } else {
            AmBackupList list;
            if (am_db_list_backups(db_path, &list, err, sizeof(err)) != 0) {
                fprintf(stderr, "[Error] %s\n", err);
                free(owned_db);
                return 1;
            }
            if (list.count == 0) {
                fprintf(stderr, "[Error] No backups found for: %s\n", db_path);
                am_db_free_backup_list(&list);
                free(owned_db);
                return 1;
            }
            snprintf(chosen, sizeof(chosen), "%s", list.items[0].path);
            am_db_free_backup_list(&list);
        }

        print_banner("Restore artwork.sqlite Backup");
        printf("Database : %s\n", db_path);
        printf("Backup   : %s\n", chosen);

        if (dry_run) {
            puts("\n[Dry-Run] Would restore backup after stopping Apple Music. No files modified.");
            free(owned_db);
            return 0;
        }

        if (!no_stop) {
            puts("\nStopping Apple Music and AMPLibraryAgent safely...");
            am_stop_apple_music(1500, 1200);
        }
        char safety[1024] = {0};
        if (am_db_restore(db_path, chosen, 1, safety, sizeof(safety), err, sizeof(err)) != 0) {
            fprintf(stderr, "\n[Error] %s\n", err);
            exit_code = 1;
        } else {
            if (safety[0]) printf("Saved pre-restore snapshot : %s\n", safety);
            puts("Restore complete and SQLite integrity check passed (ok).");
        }
    }

    free(owned_db);
    return exit_code;
}

static int is_standalone_double_click(void) {
    DWORD pids[4];
    DWORD count = GetConsoleProcessList(pids, 4);
    return (count == 1);
}

int wmain(int argc, wchar_t **wargv) {
    UINT orig_out_cp = GetConsoleOutputCP();
    UINT orig_in_cp = GetConsoleCP();
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);

    char **argv = (char **)calloc((size_t)argc + 1, sizeof(char *));
    if (!argv) {
        if (orig_out_cp != 0) SetConsoleOutputCP(orig_out_cp);
        if (orig_in_cp != 0) SetConsoleCP(orig_in_cp);
        return 1;
    }
    for (int i = 0; i < argc; i++) {
        argv[i] = am_wide_to_utf8(wargv[i]);
        if (!argv[i]) {
            for (int j = 0; j < i; j++) free(argv[j]);
            free(argv);
            if (orig_out_cp != 0) SetConsoleOutputCP(orig_out_cp);
            if (orig_in_cp != 0) SetConsoleCP(orig_in_cp);
            return 1;
        }
    }

    int rc = run_cli(argc, argv);

    for (int i = 0; i < argc; i++) free(argv[i]);
    free(argv);

    if (argc == 1 && is_standalone_double_click()) {
        puts("\nPress Enter to exit...");
        getchar();
    }

    if (orig_out_cp != 0) SetConsoleOutputCP(orig_out_cp);
    if (orig_in_cp != 0) SetConsoleCP(orig_in_cp);
    return rc;
}
