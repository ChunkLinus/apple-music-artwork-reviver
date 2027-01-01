#define WIN32_LEAN_AND_MEAN
#include "db.h"
#include "diagnostics.h"
#include "fetcher.h"
#include "musicdb.h"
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
    am_puts("==============================================================");
    am_printf("  %s\n", title);
    am_puts("==============================================================");
}

static void print_stats(const AmLibraryStats *st) {
    int64_t orphan_dead = st->orphan_in_progress + st->orphan_error;
    char sz[64];
    format_human_size(st->disk_size_bytes, sz, sizeof(sz));

    am_printf("数据库 / Database       : %s\n", st->db_path);
    am_printf("完整性 / Integrity      : %s\n", st->integrity_check);
    am_printf(
        "已缓存 / Cached (1)     : %lld (有效引用/ref: %lld, 未引用/unref: %lld)\n",
        (long long)st->cached_total,
        (long long)st->cached_referenced,
        (long long)st->cached_orphaned
    );
    am_printf("下载中 / InProgress (2) : %lld (有效引用/referenced)\n", (long long)st->ref_in_progress);
    am_printf(
        "死锁项 / Error (5)      : %lld (永久死锁/deadlocked; 影响/affects %lld / %lld 首/tracks)\n",
        (long long)st->ref_error,
        (long long)st->affected_tracks_error,
        (long long)st->total_track_mappings
    );
    am_printf(
        "孤儿项 / Orphan dead    : %lld (InProgress: %lld, Error: %lld)\n",
        (long long)orphan_dead,
        (long long)st->orphan_in_progress,
        (long long)st->orphan_error
    );
    if (st->ref_missing > 0 || st->ref_groomable > 0) {
        am_printf(
            "其他状态 / Other        : Missing(3)=%lld, Groomable(4)=%lld\n",
            (long long)st->ref_missing,
            (long long)st->ref_groomable
        );
    }
    if (st->error_by_loc_count > 0) {
        am_printf("错误源 / Error sources  : ");
        for (size_t i = 0; i < st->error_by_loc_count; i++) {
            char tmp[32];
            const char *name = am_location_type_name(st->error_by_loc[i].location_type, tmp, sizeof(tmp));
            if (i > 0) am_printf(", ");
            am_printf("%s=%lld", name, (long long)st->error_by_loc[i].count);
        }
        am_write_utf8(stdout, "\n", 1);
    }
    if (st->disk_file_count > 0 || st->disk_size_bytes > 0) {
        am_printf("磁盘缓存 / Disk cache   : %llu 个文件 / files (%s)\n", (unsigned long long)st->disk_file_count, sz);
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

    puts("  \"missing_cloud_artwork\": {");
    if (r->musicdb_checked) {
        const AmMissingReport *m = &r->missing;
        printf("    \"available\": %s,\n", m->available ? "true" : "false");
        printf("    \"album_count\": %zu,\n", m->album_count);
        printf("    \"catalog_replaced\": %d,\n", m->catalog_replaced_count);
        printf("    \"delisted\": %d,\n", m->delisted_count);
        printf("    \"mixed_albums\": %d,\n", m->mixed_album_count);
        printf("    \"unmapped_tracks\": %d,\n", m->unmapped_tracks);
        fputs("    \"skip_reason\": ", stdout);
        if (m->skip_reason[0]) print_json_escaped(stdout, m->skip_reason);
        else fputs("null", stdout);
        putchar('\n');
    } else {
        puts("    \"available\": false,");
        puts("    \"skip_reason\": \"Skipped.\"");
    }
    puts("  },");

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
    char title[256];
    snprintf(title, sizeof(title), "Apple Music Artwork Reviver v%s - 只读诊断 / Diagnostics", AM_VERSION);
    print_banner(title);
    print_stats(&r->stats);

    if (r->dns_count > 0) {
        am_puts("\n[网络与 DNS 检查 / Network & DNS]");
        for (size_t i = 0; i < r->dns_count; i++) {
            const AmDnsResult *d = &r->dns_checks[i];
            if (d->error[0]) {
                am_printf("  %-28s ERROR: %s\n", d->domain, d->error);
            } else {
                am_printf("  %-28s ", d->domain);
                for (size_t j = 0; j < d->addr_count; j++) {
                    if (j > 0) am_printf(", ");
                    am_printf("%s", d->addresses[j]);
                }
                am_printf(" [%s]\n", d->is_fake_ip ? "警告 / WARNING: FAKE-IP!" : "正常 / OK");
            }
        }
    }

    if (r->uwp_checked) {
        am_puts("\n[UWP 回环豁免 / UWP Loopback Exemption]");
        if (r->uwp_exempt == 1) am_printf("  已开启 / Enabled  : %s\n", r->uwp_detail);
        else if (r->uwp_exempt == 0) am_printf("  未开启 / Disabled : %s\n", r->uwp_detail);
        else am_printf("  未知 / Unknown    : %s\n", r->uwp_detail);
    }

    if (r->url_probe_count > 0) {
        size_t ok_cnt = 0;
        for (size_t i = 0; i < r->url_probe_count; i++) {
            if (r->url_probes[i].ok) ok_cnt++;
        }
        am_printf("\n[CDN 连通性抽检 / CDN Spot-Check] %zu/%zu 可达 / reachable (HTTP 2xx)\n", ok_cnt, r->url_probe_count);
        for (size_t i = 0; i < r->url_probe_count; i++) {
            const AmUrlProbe *p = &r->url_probes[i];
            if (p->ok) {
                am_printf("  #%zu: HTTP %d (%s)\n", i + 1, p->status_code, p->content_type[0] ? p->content_type : "unknown");
            } else if (p->status_code > 0) {
                am_printf("  #%zu: 失败 / FAILED (HTTP %d)\n", i + 1, p->status_code);
            } else {
                am_printf("  #%zu: 失败 / FAILED (%s)\n", i + 1, p->error);
            }
        }
    }

    if (r->musicdb_checked) {
        am_puts("\n[云端资料库只读检查 / Cloud Library Check (Library.musicdb, Read-Only)]");
        if (!r->missing.available) {
            am_printf("  已跳过 / Skipped : %s\n", r->missing.skip_reason);
        } else if (r->missing.album_count == 0) {
            am_printf("  健康 / Healthy   : 全部 %d 张专辑（%d 首曲目）均有封面映射 / All albums mapped.\n",
                      r->missing.total_albums, r->missing.total_tracks);
        } else {
            am_printf("  发现 / Found     : %zu 张专辑缺少封面元数据（版权替换 %d，已下架 %d；未映射曲目 %d 首）\n",
                      r->missing.album_count,
                      r->missing.catalog_replaced_count,
                      r->missing.delisted_count,
                      r->missing.unmapped_tracks);
            am_printf("                     %zu album(s) missing metadata (%d catalog-replaced, %d delisted; %d unmapped tracks)\n",
                      r->missing.album_count,
                      r->missing.catalog_replaced_count,
                      r->missing.delisted_count,
                      r->missing.unmapped_tracks);
            if (r->missing.mixed_album_count > 0) {
                am_printf("  说明 / Note      : 另有 %d 张混合专辑有部分曲目已映射，Apple Music 会借图显示 / %d mixed album(s).\n",
                          r->missing.mixed_album_count, r->missing.mixed_album_count);
            }
            am_puts("  操作 / Action    : 运行 'am-artwork-reviver missing' 查看清单，或 'missing --export' 导出封面。");
        }
    }

    am_puts("\n[诊断总结 / Summary]");
    if (r->rec_count == 0) {
        am_puts("  状态健康！未发现封面死锁、孤儿错误、缺失令牌或 Fake-IP 警告。");
        am_puts("  Healthy! No deadlocked artwork, orphan errors, missing tokens, or Fake-IP warnings found.");
    } else {
        for (size_t i = 0; i < r->rec_count; i++) {
            am_printf("  %zu. %s\n", i + 1, r->recommendations[i]);
        }
    }
}

static void print_missing_explanation(const AmMissingReport *m) {
    am_printf(
        "\n[云端资料库检查 / Cloud Library Check] 发现 %zu 张专辑在 Library.musicdb 中缺少封面元数据\n"
        "  - 版权替换（可找回高清封面）/ Catalog-replaced (recoverable) : %d 张 / album(s)\n"
        "  - 已下架或无目录ID / Delisted / unavailable                  : %d 张 / album(s)\n",
        m->album_count,
        m->catalog_replaced_count,
        m->delisted_count
    );
    if (m->mixed_album_count > 0) {
        am_printf("  - 混合专辑（已忽略，客户端可借图显示）/ Mixed (ignored)      : %d 张 / album(s)\n",
                  m->mixed_album_count);
    }
    am_puts(
        "\n  为什么本工具无法自动修复这些专辑 / Why this tool cannot auto-fix them:\n"
        "    [中文] 当版权方重新上架/替换专辑时，Apple 云端资料库会为歌曲分配新目录 ID 以保持可播，\n"
        "          但常常丢弃 'cloud-artwork-token'，导致这些歌曲根本不在 artwork.sqlite 中。\n"
        "          由于 Library.musicdb 是 Apple 加密主资料库，本工具坚持严格只读，绝不改动它。\n"
        "    [EN]  When a label replaces an album, Apple Cloud Library keeps audio playable under a new\n"
        "          catalog ID, but drops 'cloud-artwork-token' (absent from artwork.sqlite).\n"
        "          To protect your encrypted master Library.musicdb, this tool stays strictly read-only."
    );
    am_puts(
        "\n  如何手动恢复封面 / How to restore them:\n"
        "    方案 A（保留播放次数和歌单顺序）/ Option A (keep play counts & playlists):\n"
        "      先导出高清封面，再在 Apple Music 中右键专辑 -> 属性 -> 插图 -> 添加。\n"
        "      Export high-res covers below, then right-click album -> Properties -> Artwork -> Add.\n"
        "    方案 B（最快，但会清空该专辑播放记录）/ Option B (fastest):\n"
        "      在资料库中删除该专辑后重新添加 / Delete the album from your library and re-add it."
    );
}

static void print_missing_albums_list(const AmMissingReport *m, size_t max_show) {
    size_t show_cat = 0, show_del = 0;
    size_t shown = 0;
    if (m->catalog_replaced_count > 0) {
        am_puts("\n  [可找回高清封面 / Catalog-Replaced (Recoverable)]");
        for (size_t i = 0; i < m->album_count; i++) {
            const AmMissingAlbum *a = &m->albums[i];
            if (a->reason != AM_MISSING_CATALOG_REPLACED) continue;
            show_cat++;
            if (max_show == 0 || shown < max_show) {
                am_printf("    %zu. %s - %s (%d 首/track%s, trackId=%llu)\n",
                          show_cat, a->artist, a->album, a->track_count,
                          (a->track_count == 1) ? "" : "s",
                          (unsigned long long)a->catalog_track_id);
                shown++;
            }
        }
    }
    if (m->delisted_count > 0 && (max_show == 0 || shown < max_show)) {
        am_puts("\n  [已下架或无目录ID / Delisted (Unavailable)]");
        for (size_t i = 0; i < m->album_count; i++) {
            const AmMissingAlbum *a = &m->albums[i];
            if (a->reason != AM_MISSING_DELISTED) continue;
            show_del++;
            if (max_show == 0 || shown < max_show) {
                am_printf("    %zu. %s - %s (%d 首/track%s)\n",
                          show_del, a->artist, a->album, a->track_count,
                          (a->track_count == 1) ? "" : "s");
                shown++;
            }
        }
    }
    if (max_show > 0 && m->album_count > shown) {
        am_printf("\n    ... 还有 %zu 张未展示，运行 'am-artwork-reviver missing' 查看完整清单。\n"
                  "    ... and %zu more. Run 'am-artwork-reviver missing' to view the full list.\n",
                  m->album_count - shown, m->album_count - shown);
    }
}

static int run_and_print_export(const AmMissingReport *mrep, const char *out_dir, const char *country_opt) {
    am_printf("\n正在导出 %d 张可找回专辑的高清封面 / Exporting %d recoverable cover(s)...\n",
              mrep->catalog_replaced_count, mrep->catalog_replaced_count);
    am_printf("目标目录 / Folder     : %s\n", out_dir);
    if (country_opt && country_opt[0] != '\0') {
        am_printf("商店区域 / Storefront : %s\n", country_opt);
    } else {
        am_puts("商店区域 / Storefront : 自动 (优先 cn，未命中自动回退 us) / auto (cn -> us fallback)");
    }
    fflush(stdout);

    AmExportReport exp;
    char err[512] = {0};
    int rc = am_export_missing_covers(mrep, out_dir, country_opt, &exp, err, sizeof(err));
    if (rc != 0) {
        am_eprintf("\n[导出失败 / Export Failed] %s\n", err[0] ? err : "Unexpected error during cover export.");
        return 1;
    }

    am_write_utf8(stdout, "\n", 1);
    for (size_t i = 0; i < exp.item_count; i++) {
        const AmExportItemResult *it = &exp.items[i];
        if (it->ok) {
            const char *leaf = strrchr(it->file_path, '\\');
            leaf = leaf ? leaf + 1 : it->file_path;
            am_printf("  [成功/OK]   %s - %s -> %s (%dx%d)\n", it->artist, it->album, leaf, it->width, it->height);
        } else {
            am_printf("  [失败/FAIL] %s - %s (trackId=%llu): %s\n",
                      it->artist, it->album, (unsigned long long)it->catalog_track_id, it->detail);
        }
    }

    if (exp.delisted_skipped > 0) {
        am_printf("\n  提示 / Note: %d 张已下架专辑无目录 ID，已自动跳过 / %d delisted album(s) skipped.\n",
                  exp.delisted_skipped, exp.delisted_skipped);
    }

    int exit_code = 0;
    if (exp.total_attempted > 0 && exp.exported_ok == 0) {
        am_printf("\n[导出失败 / Export Failed] 0/%d 张封面导出成功。%s\n"
                  "                           0/%d cover(s) exported. Check network/proxy or try '--country us'.\n",
                  exp.total_attempted,
                  err[0] ? err : "请检查网络/代理连接，或尝试 '--country us'。",
                  exp.total_attempted);
        exit_code = 1;
    } else if (exp.failed_count > 0) {
        am_printf("\n[部分成功 / Export Partial] 成功导出 %d/%d 张封面（%d 张失败）。 / Exported %d/%d cover(s) (%d failed).\n",
                  exp.exported_ok, exp.total_attempted, exp.failed_count,
                  exp.exported_ok, exp.total_attempted, exp.failed_count);
    } else {
        am_printf("\n[导出成功 / Export OK] 成功导出 %d/%d 张高清封面！ / Exported %d/%d cover(s) successfully!\n",
                  exp.exported_ok, exp.total_attempted,
                  exp.exported_ok, exp.total_attempted);
    }
    if (exp.total_attempted > 0) {
        am_printf("  封面目录 / Folder : %s\n", exp.out_dir);
        am_printf("  使用说明 / Guide  : %s\n", exp.readme_path);
    }

    am_export_report_free(&exp);
    return exit_code;
}

static void print_missing_json(const AmMissingReport *m) {
    puts("{");
    printf("  \"available\": %s,\n", m->available ? "true" : "false");
    fputs("  \"musicdb_path\": ", stdout); print_json_escaped(stdout, m->musicdb_path); puts(",");
    fputs("  \"skip_reason\": ", stdout);
    if (m->skip_reason[0]) print_json_escaped(stdout, m->skip_reason);
    else fputs("null", stdout);
    puts(",");
    printf("  \"total_tracks\": %d,\n", m->total_tracks);
    printf("  \"mapped_tracks\": %d,\n", m->mapped_tracks);
    printf("  \"unmapped_tracks\": %d,\n", m->unmapped_tracks);
    printf("  \"total_albums\": %d,\n", m->total_albums);
    printf("  \"mixed_album_count\": %d,\n", m->mixed_album_count);
    printf("  \"catalog_replaced_count\": %d,\n", m->catalog_replaced_count);
    printf("  \"delisted_count\": %d,\n", m->delisted_count);
    puts("  \"albums\": [");
    for (size_t i = 0; i < m->album_count; i++) {
        const AmMissingAlbum *a = &m->albums[i];
        puts("    {");
        fputs("      \"album\": ", stdout); print_json_escaped(stdout, a->album); puts(",");
        fputs("      \"artist\": ", stdout); print_json_escaped(stdout, a->artist); puts(",");
        printf("      \"track_count\": %d,\n", a->track_count);
        printf("      \"orig_album_id\": %u,\n", (unsigned int)a->orig_album_id);
        printf("      \"catalog_track_id\": %llu,\n", (unsigned long long)a->catalog_track_id);
        fputs("      \"reason\": ", stdout);
        print_json_escaped(stdout, (a->reason == AM_MISSING_CATALOG_REPLACED) ? "catalog_replaced" : "delisted");
        putchar('\n');
        printf("    }%s\n", (i + 1 < m->album_count) ? "," : "");
    }
    puts("  ]");
    puts("}");
}

static int prompt_yes_no(const char *prompt) {
    am_write_utf8(stdout, prompt, strlen(prompt));
    fflush(stdout);
    char line[64];
    if (!fgets(line, (int)sizeof(line), stdin)) {
        return 0;
    }
    /* Drain remaining characters if input exceeded buffer so trailing pause works cleanly. */
    if (strchr(line, '\n') == NULL) {
        int ch;
        while ((ch = getchar()) != '\n' && ch != EOF) {
        }
    }
    char *p = line;
    while (*p && isspace((unsigned char)*p)) p++;
    return (*p == 'y' || *p == 'Y');
}

static void handle_post_repair_musicdb_check(const char *db_path, int allow_prompt) {
    AmMissingReport mrep;
    am_musicdb_scan_missing(db_path, 5000, &mrep);
    if (!mrep.available) {
        return;
    }
    if (mrep.album_count == 0) {
        am_missing_report_free(&mrep);
        return;
    }

    print_missing_explanation(&mrep);
    print_missing_albums_list(&mrep, 15);

    if (allow_prompt && mrep.catalog_replaced_count > 0) {
        char *def_dir = am_derive_default_export_dir(db_path);
        const char *use_dir = def_dir ? def_dir : "MissingArtwork";
        char prompt[1536];
        snprintf(
            prompt,
            sizeof(prompt),
            "\n是否立即为上述 %d 张可找回专辑导出高清封面到 '%s'？\n"
            "Export high-res cover(s) for %d recoverable album(s) now? [y/N]: ",
            mrep.catalog_replaced_count,
            use_dir,
            mrep.catalog_replaced_count
        );
        if (prompt_yes_no(prompt)) {
            (void)run_and_print_export(&mrep, use_dir, NULL);
        } else {
            am_puts("已跳过导出。随时可运行 'am-artwork-reviver missing --export' 导出封面。");
            am_puts("Skipped export. Run 'am-artwork-reviver missing --export' anytime.");
        }
        free(def_dir);
    } else if (mrep.catalog_replaced_count > 0) {
        am_puts("\n提示 / Tip: 运行 'am-artwork-reviver missing' 查看完整清单，或 'missing --export' 导出高清封面。");
    } else {
        am_puts("\n提示 / Tip: 运行 'am-artwork-reviver missing' 查看完整清单。");
    }

    am_missing_report_free(&mrep);
}

static void monitor_recovery(const char *db_path, int64_t start_cached, int64_t pending, int max_seconds) {
    if (max_seconds <= 0) {
        am_printf("\n[4/4] 已跳过恢复监控 (--monitor-seconds 0)。待处理项 / Pending: %lld\n", (long long)pending);
        return;
    }

    am_printf("\n[4/4] 正在监控 %lld 张封面恢复进度（最多 %d 秒）... / Monitoring %lld item(s) (up to %ds)...\n",
              (long long)pending, max_seconds, (long long)pending, max_seconds);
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
            am_printf("      [+%2ds] 数据库正忙，重试中 / DB busy, retrying (%s)\n", elapsed, err);
            continue;
        }
        int64_t delta = now.cached_total - start_cached;
        last_ref_error = now.ref_error;
        am_printf(
            "      [+%2ds] 已缓存/Cached: %lld (%+lld) | 下载中/InProg: %lld | 死锁/Err: %lld | 磁盘/Disk: %llu\n",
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
        am_printf(
            "\n[警告 / Warning] %lld 张封面再次回落为 Error (status=5)。\n"
            "                 请运行 'am-artwork-reviver diagnose' 检查 DNS Fake-IP 与 UWP 回环设置。\n"
            "                 %lld item(s) relapsed to Error (status=5). Run 'diagnose' to check DNS/UWP.\n",
            (long long)last_ref_error,
            (long long)last_ref_error
        );
    } else if (last_in_progress == 0) {
        am_puts("\n完成！请切回 Apple Music 查看已恢复的专辑封面。");
        am_puts("Done! Switch back to Apple Music to verify your restored album artwork.");
    } else {
        am_printf(
            "\n监控结束（仍有 %lld 张封面在 Apple Music 后台下载中），请切回客户端查看。\n"
            "Done monitoring (%lld item(s) still downloading in Apple Music).\n",
            (long long)last_in_progress,
            (long long)last_in_progress
        );
    }
}

static void print_usage(void) {
    am_printf(
        "Apple Music Artwork Reviver v%s (纯 C 零依赖封面修复工具 / pure C, zero-dependency)\n"
        "\n"
        "用法 / Usage:\n"
        "  am-artwork-reviver [command] [options]\n"
        "\n"
        "子命令 / Commands:\n"
        "  diagnose              只读健康、Fake-IP DNS、UWP、CDN 与 Library.musicdb 诊断\n"
        "                        Read-only health, Fake-IP DNS, UWP, CDN & Library.musicdb check\n"
        "  repair                受控并发直连拉取死锁封面、清理孤儿并启动客户端（默认）\n"
        "                        Direct-fetch deadlocked covers, clean orphans (default)\n"
        "  missing               只读审计 Library.musicdb 缺失封面元数据的专辑\n"
        "                        List albums missing artwork token in Library.musicdb (read-only)\n"
        "  backups               列出 artwork.sqlite 历史备份 / List existing backups\n"
        "  restore               安全恢复历史备份 / Restore a previous backup safely\n",
        AM_VERSION
    );
    am_puts(
        "\n选项 / Options:\n"
        "  --db <path>           指定 artwork.sqlite 路径 / Path to artwork.sqlite (auto-detected)\n"
        "  --dry-run             仅只读检查，不做任何修改 / Inspect only; make no changes\n"
        "  --unlock-only         跳过直连下载，仅重置 status=5 -> 2 / Unlock only (repair)\n"
        "  --concurrency <N>     直连下载并发线程数 1..32（默认 12）/ Direct-fetch threads (default: 12)\n"
        "  --no-launch           修复后不自动启动 Apple Music / Do not launch Apple Music\n"
        "  --no-stop             不停止正在运行的 Apple Music / Do not stop Apple Music\n"
        "  --no-clean-orphans    保留孤儿死锁记录 / Keep unreferenced dead rows\n"
        "  --no-musicdb          跳过 Library.musicdb 只读检查 / Skip Library.musicdb check\n"
        "  --keep-backups <N>    保留备份份数（默认 3，0=全保留）/ Rotating backups (default: 3)"
    );
    am_puts(
        "  --monitor-seconds <S> 恢复进度监控秒数（默认 30）/ Monitor duration in seconds (default: 30)\n"
        "  --check-urls <N>      抽检 N 条 CDN 地址可达性 (diagnose) / Spot-check N CDN URLs\n"
        "  --no-network          跳过 DNS 与 UWP 检查 (diagnose) / Skip DNS and UWP checks\n"
        "  --skip-integrity      跳过 SQLite 完整性校验 (diagnose) / Skip integrity_check\n"
        "  --export              导出可找回专辑的高清封面 (missing) / Export high-res covers\n"
        "  --out-dir <path>      指定封面导出目录 (missing --export) / Output folder for covers\n"
        "  --country <code>      指定商店区码如 cn/us（默认 cn -> us）/ Storefront country code\n"
        "  --file <path>         指定待恢复备份文件 (restore) / Specific backup path\n"
        "  --json                输出机器可读 JSON (diagnose, missing, backups)\n"
        "  -h, --help            显示帮助 / Show this help message\n"
        "  -V, --version         显示版本与 SQLite 运行时 / Show version info"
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

static int is_standalone_double_click(void) {
    DWORD pids[4];
    DWORD count = GetConsoleProcessList(pids, 4);
    return (count == 1);
}

static int run_cli(int argc, char **argv) {
    const char *cmd = "repair";
    const char *db_opt = NULL;
    const char *file_opt = NULL;
    const char *out_dir_opt = NULL;
    const char *country_opt = NULL;
    int dry_run = 0;
    int unlock_only = 0;
    int concurrency = 12;
    int no_launch = 0;
    int no_stop = 0;
    int no_clean_orphans = 0;
    int no_musicdb = 0;
    int keep_backups = 3;
    int monitor_seconds = 30;
    int check_urls = 0;
    int no_network = 0;
    int skip_integrity = 0;
    int do_export = 0;
    int json_out = 0;

    int i = 1;
    if (i < argc && argv[i][0] != '-') {
        if (strcmp(argv[i], "diagnose") == 0 ||
            strcmp(argv[i], "repair") == 0 ||
            strcmp(argv[i], "missing") == 0 ||
            strcmp(argv[i], "backups") == 0 ||
            strcmp(argv[i], "restore") == 0) {
            cmd = argv[i++];
        } else {
            am_eprintf("[错误 / Error] 未知命令 / Unknown command: %s\n\n", argv[i]);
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
            am_printf("am-artwork-reviver %s (winsqlite3 %s)\n", AM_VERSION, sq ? sq->libversion() : "unavailable");
            return 0;
        } else if (strcmp(a, "--db") == 0 && i < argc) {
            db_opt = argv[i++];
        } else if (strcmp(a, "--file") == 0 && i < argc) {
            file_opt = argv[i++];
        } else if (strcmp(a, "--out-dir") == 0 && i < argc) {
            out_dir_opt = argv[i++];
        } else if (strcmp(a, "--country") == 0 && i < argc) {
            country_opt = argv[i++];
        } else if (strcmp(a, "--dry-run") == 0) {
            dry_run = 1;
        } else if (strcmp(a, "--unlock-only") == 0) {
            unlock_only = 1;
        } else if (strcmp(a, "--no-launch") == 0) {
            no_launch = 1;
        } else if (strcmp(a, "--no-stop") == 0) {
            no_stop = 1;
        } else if (strcmp(a, "--no-clean-orphans") == 0) {
            no_clean_orphans = 1;
        } else if (strcmp(a, "--no-musicdb") == 0) {
            no_musicdb = 1;
        } else if (strcmp(a, "--no-network") == 0) {
            no_network = 1;
        } else if (strcmp(a, "--skip-integrity") == 0) {
            skip_integrity = 1;
        } else if (strcmp(a, "--export") == 0) {
            do_export = 1;
        } else if (strcmp(a, "--json") == 0) {
            json_out = 1;
        } else if (strcmp(a, "--concurrency") == 0 && i < argc) {
            if (parse_int_arg(argv[i++], 1, &concurrency) != 0 || concurrency > 32) {
                am_eprintf("[错误 / Error] --concurrency 参数无效，范围必须为 1..32 / Invalid --concurrency (1..32).\n");
                return 1;
            }
        } else if (strcmp(a, "--keep-backups") == 0 && i < argc) {
            if (parse_int_arg(argv[i++], 0, &keep_backups) != 0) {
                am_eprintf("[错误 / Error] --keep-backups 参数无效 / Invalid --keep-backups value.\n");
                return 1;
            }
        } else if (strcmp(a, "--monitor-seconds") == 0 && i < argc) {
            if (parse_int_arg(argv[i++], 0, &monitor_seconds) != 0) {
                am_eprintf("[错误 / Error] --monitor-seconds 参数无效 / Invalid --monitor-seconds value.\n");
                return 1;
            }
        } else if (strcmp(a, "--check-urls") == 0 && i < argc) {
            if (parse_int_arg(argv[i++], 0, &check_urls) != 0) {
                am_eprintf("[错误 / Error] --check-urls 参数无效 / Invalid --check-urls value.\n");
                return 1;
            }
        } else {
            am_eprintf("[错误 / Error] 未知或缺少参数值的选项 / Unknown or incomplete option: %s\n", a);
            return 1;
        }
    }

    if (json_out &&
        strcmp(cmd, "diagnose") != 0 &&
        strcmp(cmd, "backups") != 0 &&
        !(strcmp(cmd, "missing") == 0 && !do_export)) {
        am_eprintf("[错误 / Error] --json 仅支持 diagnose、backups 及未带 --export 的 missing 命令。\n");
        return 1;
    }

    char *owned_db = NULL;
    const char *db_path = db_opt;
    if (!db_path) {
        owned_db = am_find_default_db_path();
        db_path = owned_db;
    }
    if (!db_path || db_path[0] == '\0') {
        am_eprintf("[错误 / Error] 无法自动定位 artwork.sqlite，请通过 --db <路径> 手动指定。\n"
                   "               Could not locate artwork.sqlite automatically. Pass --db <path>.\n");
        free(owned_db);
        return 1;
    }

    char err[512] = {0};
    int exit_code = 0;

    if (strcmp(cmd, "diagnose") == 0) {
        AmDiagReport report;
        if (am_run_diagnostics(
                db_path,
                !skip_integrity,
                !no_network,
                (size_t)check_urls,
                !no_musicdb,
                &report,
                err,
                sizeof(err)
            ) != 0) {
            am_eprintf("[错误 / Error] %s\n", err);
            exit_code = 1;
        } else {
            if (json_out) print_diag_json(&report);
            else print_diag_text(&report);
            am_diag_free(&report);
        }
    } else if (strcmp(cmd, "missing") == 0) {
        AmMissingReport mrep;
        am_musicdb_scan_missing(db_path, 5000, &mrep);
        if (json_out) {
            print_missing_json(&mrep);
        } else {
            char title[256];
            snprintf(title, sizeof(title), "Apple Music Artwork Reviver v%s - 云端缺失封面审计 / Missing", AM_VERSION);
            print_banner(title);
            if (!mrep.available) {
                am_eprintf("[错误 / Error] 无法扫描 Library.musicdb / Could not scan: %s\n", mrep.skip_reason);
                am_missing_report_free(&mrep);
                free(owned_db);
                return 1;
            }
            am_printf("资料库 / Library.musicdb : %s\n", mrep.musicdb_path);
            am_printf("专辑统计 / Total albums  : %d (共 %d 首曲目; 已映射/mapped: %d, 未映射/unmapped: %d)\n",
                      mrep.total_albums, mrep.total_tracks, mrep.mapped_tracks, mrep.unmapped_tracks);
            if (mrep.album_count == 0) {
                am_puts("\n[正常 / OK] Library.musicdb 中所有专辑在 artwork.sqlite 里均有封面映射！");
                am_puts("            All albums in Library.musicdb have artwork mappings in artwork.sqlite!");
            } else {
                print_missing_explanation(&mrep);
                print_missing_albums_list(&mrep, 0);
                if (do_export) {
                    if (mrep.catalog_replaced_count == 0) {
                        am_puts("\n[提示 / OK] 没有可找回（版权替换）的缺失封面专辑需要导出。 / No recoverable albums to export.");
                    } else {
                        char *def_dir = NULL;
                        const char *use_dir = out_dir_opt;
                        if (!use_dir || use_dir[0] == '\0') {
                            def_dir = am_derive_default_export_dir(db_path);
                            use_dir = def_dir ? def_dir : "MissingArtwork";
                        }
                        exit_code = run_and_print_export(&mrep, use_dir, country_opt);
                        free(def_dir);
                    }
                } else if (mrep.catalog_replaced_count > 0) {
                    am_puts("\n提示 / Tip: 加上 '--export' 参数即可批量下载上述可找回专辑的高清封面。");
                    am_puts("            Add '--export' to download high-res covers for recoverable albums.");
                }
            }
        }
        am_missing_report_free(&mrep);
    } else if (strcmp(cmd, "repair") == 0) {
        char title[256];
        snprintf(title, sizeof(title), "Apple Music Artwork Reviver v%s (封面修复工具)", AM_VERSION);
        print_banner(title);

        AmLibraryStats before;
        if (am_db_query_stats(db_path, 0, 5000, &before, err, sizeof(err)) != 0) {
            am_eprintf("\n[错误 / Error] %s\n", err);
            free(owned_db);
            return 1;
        }
        print_stats(&before);

        if (dry_run) {
            am_puts("\n[演练模式 / Dry-Run] 只读检查完成，未停止任何进程或修改任何文件。");
            am_puts("                     Read-only inspection succeeded. No processes stopped and no files modified.");
            if (!no_musicdb) {
                handle_post_repair_musicdb_check(db_path, 0);
            }
            free(owned_db);
            return 0;
        }

        int is_double_click = (argc == 1 && is_standalone_double_click());
        int clean_orphans = !no_clean_orphans;
        int64_t orphan_dead = before.orphan_in_progress + before.orphan_error;
        int needs_direct = (!unlock_only) && (before.ref_error > 0 || before.ref_in_progress > 0);
        int needs_write = (before.ref_error > 0) || (clean_orphans && orphan_dead > 0) || needs_direct;
        int64_t pending = before.ref_in_progress;
        size_t direct_succeeded = 0;

        if (!needs_write && pending == 0) {
            am_puts("\n[正常 / OK] artwork.sqlite 中所有在用封面均已缓存（0 个死锁）。");
            am_puts("            All referenced artwork in artwork.sqlite is already cached (0 deadlocks).");
        } else {
            if (needs_write) {
                if (!no_stop) {
                    am_puts("\n[1/4] 正在安全停止 Apple Music 与后台服务... / Stopping Apple Music safely...");
                    am_stop_apple_music(1500, 1200);
                } else {
                    am_puts("\n[1/4] 已跳过停止进程 / Skipping process stop.");
                }

                am_puts("[2/4] 正在备份 artwork.sqlite (+ WAL/SHM)... / Backing up artwork.sqlite...");
                char backup_path[1024] = {0};
                if (am_db_backup(db_path, keep_backups, backup_path, sizeof(backup_path), err, sizeof(err)) != 0) {
                    am_eprintf("\n[错误 / Error] %s\n", err);
                    free(owned_db);
                    return 1;
                }
                am_printf("      备份路径 / Backup : %s\n", backup_path);

                if (needs_direct) {
                    am_puts("[3/4] 正在通过 CDN 受控并发直连拉取封面（绕过 Apple 并发风暴）...");
                    am_puts("      Direct-fetching artwork via CDN (bypassing Apple DAAP storm)...");
                    AmPendingArtwork *items = NULL;
                    size_t item_count = 0;
                    if (am_db_list_pending_artwork(db_path, 10000, &items, &item_count, err, sizeof(err)) != 0) {
                        am_eprintf("\n[错误 / Error] %s\n", err);
                        free(owned_db);
                        return 1;
                    }
                    AmFetchStats fstats;
                    memset(&fstats, 0, sizeof(fstats));
                    if (item_count > 0) {
                        if (am_fetch_and_backfill_artwork(
                                db_path,
                                items,
                                item_count,
                                concurrency,
                                10000,
                                &fstats,
                                err,
                                sizeof(err)
                            ) != 0) {
                            free(items);
                            am_eprintf("\n[错误 / Error] %s\n", err);
                            free(owned_db);
                            return 1;
                        }
                        free(items);
                        direct_succeeded = fstats.succeeded;
                        am_printf(
                            "      直连结果 / Direct : 成功/OK %zu/%zu | 失败/Failed: %zu | 非CDN移交/Deferred: %zu | 完整性: %s\n",
                            fstats.succeeded,
                            fstats.direct_candidates,
                            fstats.failed,
                            fstats.skipped_non_cdn,
                            fstats.integrity_check
                        );
                    }
                } else {
                    am_puts("[3/4] 正在解锁死锁状态并清理孤儿记录... / Repairing statuses and cleaning orphans...");
                }

                AmRepairResult res;
                if (am_db_repair(db_path, clean_orphans, keep_backups, 0, 10000, &res, err, sizeof(err)) != 0) {
                    am_eprintf("\n[错误 / Error] %s\n", err);
                    free(owned_db);
                    return 1;
                }
                am_printf(
                    "      解锁/Unlocked =5  : %d | 清理孤儿/Orphans: %d (sources: %d) | 完整性/Integrity: %s\n",
                    res.reset_error_count,
                    res.cleaned_orphan_count,
                    res.cleaned_source_count,
                    res.integrity_check
                );
                pending = res.pending_download_count;
            }

            if (pending == 0 && direct_succeeded == 0) {
                am_puts("[4/4] 孤儿记录清理完成，无待下载封面。 / Orphan cleanup complete. No pending downloads.");
            } else if (no_launch) {
                am_printf("[4/4] 已跳过启动 Apple Music。剩余待处理项 / Remaining pending: %lld\n", (long long)pending);
            } else if (pending == 0 && direct_succeeded > 0) {
                if (am_launch_apple_music(NULL) != 0) {
                    am_eprintf(
                        "\n[错误 / Error] 无法自动启动 Apple Music，请手动打开查看已恢复的封面。\n"
                        "               Failed to launch Apple Music automatically. Please open it manually.\n"
                    );
                    exit_code = 1;
                } else {
                    am_printf("\n[4/4] 完成！已直接恢复 %zu 张封面并启动 Apple Music。\n"
                              "      Done! Directly restored %zu artwork item(s) and launched Apple Music.\n",
                              direct_succeeded, direct_succeeded);
                }
            } else {
                AmLibraryStats after;
                int64_t start_cached = before.cached_total;
                if (am_db_query_stats(db_path, 0, 5000, &after, err, sizeof(err)) == 0) {
                    start_cached = after.cached_total;
                }
                if (am_launch_apple_music(NULL) != 0) {
                    am_eprintf(
                        "\n[错误 / Error] 无法自动启动 Apple Music，请手动打开继续下载剩余 %lld 张封面。\n"
                        "               Failed to launch Apple Music automatically (%lld item(s) pending).\n",
                        (long long)pending,
                        (long long)pending
                    );
                    exit_code = 1;
                } else {
                    monitor_recovery(db_path, start_cached, pending, monitor_seconds);
                }
            }
        }

        if (!no_musicdb) {
            handle_post_repair_musicdb_check(db_path, is_double_click);
        }
    } else if (strcmp(cmd, "backups") == 0) {
        AmBackupList list;
        if (am_db_list_backups(db_path, &list, err, sizeof(err)) != 0) {
            am_eprintf("[错误 / Error] %s\n", err);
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
            char title[256];
            snprintf(title, sizeof(title), "备份列表 / Artwork Database Backups (%zu)", list.count);
            print_banner(title);
            if (list.count == 0) {
                am_printf("未找到备份文件 / No backups found for: %s\n", db_path);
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
                    am_printf("  %zu. %s  (%s, %s)\n", k + 1, name, sz, tbuf);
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
                am_eprintf("[错误 / Error] %s\n", err);
                free(owned_db);
                return 1;
            }
            if (list.count == 0) {
                am_eprintf("[错误 / Error] 未找到备份文件 / No backups found for: %s\n", db_path);
                am_db_free_backup_list(&list);
                free(owned_db);
                return 1;
            }
            snprintf(chosen, sizeof(chosen), "%s", list.items[0].path);
            am_db_free_backup_list(&list);
        }

        print_banner("恢复备份 / Restore artwork.sqlite Backup");
        am_printf("目标数据库 / Database : %s\n", db_path);
        am_printf("待恢复备份 / Backup   : %s\n", chosen);

        if (dry_run) {
            am_puts("\n[演练模式 / Dry-Run] 将在停止 Apple Music 后恢复该备份，当前未修改任何文件。");
            am_puts("                     Would restore backup after stopping Apple Music. No files modified.");
            free(owned_db);
            return 0;
        }

        if (!no_stop) {
            am_puts("\n正在安全停止 Apple Music 与后台服务... / Stopping Apple Music safely...");
            am_stop_apple_music(1500, 1200);
        }
        char safety[1024] = {0};
        if (am_db_restore(db_path, chosen, 1, safety, sizeof(safety), err, sizeof(err)) != 0) {
            am_eprintf("\n[错误 / Error] %s\n", err);
            exit_code = 1;
        } else {
            if (safety[0]) am_printf("恢复前快照 / Snapshot : %s\n", safety);
            am_puts("恢复完成且 SQLite 完整性校验通过 (ok)。 / Restore complete and integrity check passed.");
        }
    }

    free(owned_db);
    return exit_code;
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
        am_puts("\n按回车键退出... / Press Enter to exit...");
        getchar();
    }

    fflush(stdout);
    fflush(stderr);
    if (orig_out_cp != 0) SetConsoleOutputCP(orig_out_cp);
    if (orig_in_cp != 0) SetConsoleCP(orig_in_cp);
    return rc;
}
