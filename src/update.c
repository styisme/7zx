/* update.c -- u / d / rn
 *
 * The 7z container is not an editable format: entries live in solid blocks and
 * the header sits at the end. Rewriting one entry in place would mean rewriting
 * the whole archive anyway, so all three commands take the safest route:
 *
 *   1. unpack the archive into <archive>.7zxtmp/          (full fidelity)
 *   2. change that directory tree                          (add / delete / rename)
 *   3. rebuild a fresh archive from the tree, then swap it in
 *
 * Advantages: the header, the coder chain, attributes and timestamps stay
 * consistent without a single line of extra container code, and a failure in
 * step 3 leaves the original archive untouched (the new one is only renamed
 * over it after it was written and closed).
 */
#include "z7x.h"
#include "version_gen.h"

/* ------------------------------------------------------------- temp helpers */
static void tmp_dir_for(const char *arc, char *out, size_t cap)
{
  zx_strcpy(out, cap, arc);
  zx_strcat(out, cap, ".7zxtmp");
}

static void new_arc_for(const char *arc, char *out, size_t cap)
{
  zx_strcpy(out, cap, arc);
  zx_strcat(out, cap, ".7zxnew");
}

static int extract_into(const char *arc, const char *dir)
{
  ZxOptions o;
  zx_memset(&o, 0, sizeof(o));
  o.overwrite = 1;
  o.quiet = 1;
  return zx_archive_read(arc, dir, 'x', &o, NULL, 0);
}

/* arc-relative name -> path below the temp root (native separators) */
static void tmp_path(const char *root, const char *arcName, char *out, size_t cap)
{
  char rel[Z7X_PATH_MAX];
  zx_strcpy(rel, sizeof(rel), arcName);
  zx_path_to_native(rel);
  while (rel[0] == '\\' || rel[0] == '/') {
    size_t k;
    for (k = 0; rel[k]; k++) rel[k] = rel[k + 1];
  }
  if (root && *root) zx_path_join(out, cap, root, rel);
  else zx_strcpy(out, cap, rel);
}

/* --------------------------------------------------------- tree collecting */
static int collect_tree(ZxItem **arr, unsigned *n, unsigned *cap,
                        const char *root, const char *rel, int depth)
{
  char dirDisk[Z7X_PATH_MAX * 2];
  ZxDirIter it;

  if (depth > 64) return 1;
  (void)dirDisk;

  {
    char scan[Z7X_PATH_MAX * 2];
    if (rel && *rel) tmp_path(root, rel, scan, sizeof(scan));
    else zx_strcpy(scan, sizeof(scan), root);
    if (!zx_dir_open(&it, scan)) return 1;
  }

  for (;;) {
    int r = zx_dir_next(&it);
    char childDisk[Z7X_PATH_MAX * 2], childArc[Z7X_PATH_MAX];
    U64 size = 0, mtime = 0;
    U32 attrib = 0;
    Bool isDir = 0;

    if (r == 0) break;
    if (r < 0) { zx_dir_close(&it); return 0; }

    if (rel && *rel) {
      zx_strcpy(childArc, sizeof(childArc), rel);
      zx_strcat(childArc, sizeof(childArc), "\\");
      zx_strcat(childArc, sizeof(childArc), it.name);
    } else {
      zx_strcpy(childArc, sizeof(childArc), it.name);
    }
    tmp_path(root, childArc, childDisk, sizeof(childDisk));

    if (!zx_stat(childDisk, &size, &attrib, &mtime, &isDir)) continue;

    if (!zx_item_add(arr, n, cap, childDisk, childArc,
                     isDir ? 0 : size, attrib, mtime, isDir)) {
      zx_dir_close(&it);
      return 0;
    }
    if (isDir) {
      if (!collect_tree(arr, n, cap, root, childArc, depth + 1)) {
        zx_dir_close(&it);
        return 0;
      }
    }
  }
  zx_dir_close(&it);
  return 1;
}

/* rebuild the archive from the temp tree and swap it in */
static int rebuild_from_tree(const char *arc, const char *root, const ZxOptions *opt)
{
  ZxItem *items = NULL;
  unsigned n = 0, cap = 0;
  char newArc[Z7X_PATH_MAX * 2];
  int rc;

  if (!collect_tree(&items, &n, &cap, root, "", 0)) {
    if (items) zx_free(items);
    zx_outs("\nERROR: cannot read back the temporary tree\n");
    return 2;
  }
  new_arc_for(arc, newArc, sizeof(newArc));
  zx_unlink(newArc);
  rc = zx_archive_create(newArc, items, n, opt);
  if (items) zx_free(items);
  if (rc != 0) {
    zx_outs("\nERROR: rebuilding the archive failed, original left untouched\n");
    zx_unlink(newArc);
    return 2;
  }
  if (zx_exists(arc)) zx_unlink(arc);
  if (!zx_rename(newArc, arc)) {
    zx_outs("\nERROR: cannot replace ");
    zx_outs(arc);
    zx_outs("\n");
    return 2;
  }
  return 0;
}

/* ---------------------------------------------------------------- commands */
int zx_archive_update(const char *arc, ZxItem *newItems, unsigned nItems,
                      ZxOptions *opt)
{
  char tmp[Z7X_PATH_MAX * 2];
  unsigned k;
  int rc;

  if (!zx_exists(arc)) {
    /* 7-Zip does the same: "u" on a missing archive simply creates it */
    rc = zx_archive_create(arc, newItems, nItems, opt);
    if (rc == 0 && opt->delete_src) {
      for (k = 0; k < nItems; k++)
        if (!newItems[k].is_dir) zx_unlink(newItems[k].disk);
    }
    return rc;
  }

  tmp_dir_for(arc, tmp, sizeof(tmp));
  zx_rmdir_tree(tmp);
  if (!zx_mkdir_all(tmp)) {
    zx_outs("\nERROR: cannot create temp folder ");
    zx_outs(tmp);
    zx_outs("\n");
    return 2;
  }
  if (extract_into(arc, tmp) != 0) {
    zx_rmdir_tree(tmp);
    zx_outs("\nERROR: cannot unpack the existing archive\n");
    return 2;
  }

  zx_outs("Updating archive: ");
  zx_outs(arc);
  zx_outs("\n\n");

  for (k = 0; k < nItems; k++) {
    ZxItem *it = &newItems[k];
    char dest[Z7X_PATH_MAX * 2];
    U64 osize = 0, omtime = 0;
    U32 oattr = 0;
    Bool oisdir = 0;

    tmp_path(tmp, it->arc, dest, sizeof(dest));
    if (it->is_dir) {
      zx_mkdir_all(dest);
      continue;
    }
    if (zx_stat(dest, &osize, &oattr, &omtime, &oisdir) && !oisdir &&
        osize == it->size && omtime == it->mtime) {
      zx_outs("  same  ");
      zx_outs(it->arc);
      zx_outs("\n");
      continue;
    }
    if (zx_exists(dest)) {
      zx_unlink(dest);
      zx_outs("  upd   ");
    } else {
      zx_outs("  add   ");
    }
    zx_outs(it->arc);
    zx_outs("\n");
    {
      char parent[Z7X_PATH_MAX * 2];
      size_t q;
      zx_strcpy(parent, sizeof(parent), dest);
      for (q = zx_strlen(parent); q > 0; q--) {
        if (parent[q - 1] == '\\' || parent[q - 1] == '/') { parent[q - 1] = 0; break; }
      }
      if (parent[0]) zx_mkdir_all(parent);
    }
    if (!zx_copy_file(it->disk, dest, it->mtime, it->attrib)) {
      zx_outs("\nERROR: cannot copy ");
      zx_outs(it->disk);
      zx_outs("\n");
      zx_rmdir_tree(tmp);
      return 2;
    }
  }

  zx_outs("\n");
  rc = rebuild_from_tree(arc, tmp, opt);
  zx_rmdir_tree(tmp);
  if (rc == 0 && opt->delete_src) {
    for (k = 0; k < nItems; k++)
      if (!newItems[k].is_dir) zx_unlink(newItems[k].disk);
  }
  return rc;
}

static int delete_matching(const char *root, const char *rel,
                           char **masks, unsigned n, unsigned *hits)
{
  char scan[Z7X_PATH_MAX * 2];
  ZxDirIter it;

  if (rel && *rel) tmp_path(root, rel, scan, sizeof(scan));
  else zx_strcpy(scan, sizeof(scan), root);
  if (!zx_dir_open(&it, scan)) return 1;

  for (;;) {
    int r = zx_dir_next(&it);
    char childDisk[Z7X_PATH_MAX * 2], childArc[Z7X_PATH_MAX];
    U64 size = 0, mtime = 0;
    U32 attrib = 0;
    Bool isDir = 0;
    unsigned i;
    int hit = 0;

    if (r == 0) break;
    if (r < 0) { zx_dir_close(&it); return 0; }

    if (rel && *rel) {
      zx_strcpy(childArc, sizeof(childArc), rel);
      zx_strcat(childArc, sizeof(childArc), "\\");
      zx_strcat(childArc, sizeof(childArc), it.name);
    } else {
      zx_strcpy(childArc, sizeof(childArc), it.name);
    }
    tmp_path(root, childArc, childDisk, sizeof(childDisk));
    if (!zx_stat(childDisk, &size, &attrib, &mtime, &isDir)) continue;

    for (i = 0; i < n && !hit; i++) {
      if (zx_wild_match(masks[i], childArc)) hit = 1;
      else if (zx_wild_match(masks[i], it.name)) hit = 1;
    }

    if (hit) {
      zx_outs(isDir ? "  dir   " : "  del   ");
      zx_outs(childArc);
      zx_outs("\n");
      if (isDir) zx_rmdir_tree(childDisk);
      else zx_unlink(childDisk);
      (*hits)++;
      continue;
    }
    if (isDir) {
      if (!delete_matching(root, childArc, masks, n, hits)) {
        zx_dir_close(&it);
        return 0;
      }
    }
  }
  zx_dir_close(&it);
  return 1;
}

int zx_archive_delete(const char *arc, char **masks, unsigned n,
                      const ZxOptions *opt)
{
  char tmp[Z7X_PATH_MAX * 2];
  unsigned hits = 0;
  int rc;

  if (!zx_exists(arc)) {
    zx_outs("\nERROR: archive not found: ");
    zx_outs(arc);
    zx_outs("\n");
    return 2;
  }
  tmp_dir_for(arc, tmp, sizeof(tmp));
  zx_rmdir_tree(tmp);
  if (!zx_mkdir_all(tmp)) return 2;
  if (extract_into(arc, tmp) != 0) {
    zx_rmdir_tree(tmp);
    zx_outs("\nERROR: cannot unpack the existing archive\n");
    return 2;
  }

  zx_outs("Deleting from archive: ");
  zx_outs(arc);
  zx_outs("\n\n");
  if (!delete_matching(tmp, "", masks, n, &hits)) {
    zx_rmdir_tree(tmp);
    return 2;
  }
  if (!hits) {
    zx_outs("WARNING: no entries matched, archive left unchanged\n");
    zx_rmdir_tree(tmp);
    return 1;
  }
  zx_outs("\n");
  rc = rebuild_from_tree(arc, tmp, opt);
  zx_rmdir_tree(tmp);
  return rc;
}

int zx_archive_rename(const char *arc, char **pairs, unsigned nPairs,
                      const ZxOptions *opt)
{
  char tmp[Z7X_PATH_MAX * 2];
  unsigned k;
  int rc;

  if (!zx_exists(arc)) {
    zx_outs("\nERROR: archive not found: ");
    zx_outs(arc);
    zx_outs("\n");
    return 2;
  }
  tmp_dir_for(arc, tmp, sizeof(tmp));
  zx_rmdir_tree(tmp);
  if (!zx_mkdir_all(tmp)) return 2;
  if (extract_into(arc, tmp) != 0) {
    zx_rmdir_tree(tmp);
    zx_outs("\nERROR: cannot unpack the existing archive\n");
    return 2;
  }

  zx_outs("Renaming in archive: ");
  zx_outs(arc);
  zx_outs("\n\n");

  for (k = 0; k < nPairs; k++) {
    const char *fromArc = pairs[k * 2];
    const char *toArc = pairs[k * 2 + 1];
    char from[Z7X_PATH_MAX * 2], to[Z7X_PATH_MAX * 2], parent[Z7X_PATH_MAX * 2];
    size_t q;

    tmp_path(tmp, fromArc, from, sizeof(from));
    tmp_path(tmp, toArc, to, sizeof(to));
    if (!zx_exists(from)) {
      zx_outs("\nERROR: no such entry in the archive: ");
      zx_outs(fromArc);
      zx_outs("\n");
      zx_rmdir_tree(tmp);
      return 2;
    }
    zx_strcpy(parent, sizeof(parent), to);
    for (q = zx_strlen(parent); q > 0; q--) {
      if (parent[q - 1] == '\\' || parent[q - 1] == '/') { parent[q - 1] = 0; break; }
    }
    if (parent[0]) zx_mkdir_all(parent);
    if (zx_exists(to)) zx_unlink(to);
    if (!zx_rename(from, to)) {
      zx_outs("\nERROR: cannot rename ");
      zx_outs(fromArc);
      zx_outs(" -> ");
      zx_outs(toArc);
      zx_outs("\n");
      zx_rmdir_tree(tmp);
      return 2;
    }
    zx_outs("  rn    ");
    zx_outs(fromArc);
    zx_outs(" -> ");
    zx_outs(toArc);
    zx_outs("\n");
  }

  zx_outs("\n");
  rc = rebuild_from_tree(arc, tmp, opt);
  zx_rmdir_tree(tmp);
  return rc;
}
