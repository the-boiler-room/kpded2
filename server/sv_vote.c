/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/*
 * sv_vote.c: Authoritative KPX server-side voting engine for kpded2.
 *
 * Handles:
 *   - "\x7fp vmaps", "\x7fp vcall <map|server|kick|restart|cvar>", "\x7fp vcast <yes|no|abstain>"
 *   - Backwards-compatible console commands: votemap, voteserver/votemove, votekick, voterestart,
 *     voteset/votecvar, "vote set <cvar> <val>", callvote, plus yes/no/abstain while a KPX vote is active.
 *   - Leaves JoyBots / MonkeyMod bot votes ("vote bots|nobots|levelbots|botskill|botchat|morebots|lessbots|botcount")
 *     and admin commands untouched so mods keep full ownership of bot & mod-specific votes.
 */
#if KINGPIN

#include "server.h"
#include "../qcommon/cl_votecore.h"
#include "sv_vote.h"

#include <ctype.h>

static cvar_t	*sv_allow_vote = NULL;
static cvar_t	*sv_allow_vote_server = NULL;
static cvar_t	*sv_vote_duration = NULL;
static cvar_t	*sv_vote_maplist = NULL;

typedef struct
{
	qboolean	active;
	int			kind;					/* KP_VKIND_* */
	char		arg[MAX_QPATH];			/* map bsp name, server addr, kick target, or cvar name */
	char		arg2[64];				/* cvar value for KP_VKIND_CVAR */
	int			kick_slot;
	char		desc[KP_VOTE_DESC_LEN];
	int			caller_slot;
	int			start_ms;
	int			duration_ms;
	int			choices[KP_VOTE_MAX_VOTERS];
	int			last_active_players;
	int			last_spec_players;
	qboolean	pending_move;
	int			pending_move_ms;
	char		pending_move_addr[KP_VOTE_ADDR_LEN];
	char		pending_move_desc[KP_VOTE_DESC_LEN];
} sv_vote_state_t;

static sv_vote_state_t	sv_vote;
static kp_vote_map_t	sv_vote_maps[KP_VOTE_MAX_MAPS];
static int				sv_vote_map_count = 0;
static int				sv_vote_cache_dm = -1;
static int				sv_vote_cache_tp = -1;
static char				sv_vote_cache_gamedir[MAX_OSPATH];
static char				sv_vote_cache_maplist[256];
static qboolean			sv_vote_cache_valid = false;
static kp_vote_map_t	sv_vote_scan_all[KP_VOTE_MAX_MAPS];
static int				sv_vote_scan_all_count = 0;
static char				**sv_vote_scan_files = NULL;
static int				sv_vote_scan_num = 0;
static int				sv_vote_scan_pos = 0;
static qboolean			sv_vote_scan_active = false;
static int				sv_vote_scan_dm = -1;
static int				sv_vote_scan_tp = -1;
static char				sv_vote_scan_gamedir[MAX_OSPATH];
static char				sv_vote_scan_maplist[256];

/* Persistent per-gamedir map play counts for "Popular" sort in the F4 map voting menu */
typedef struct
{
	char	bsp[KP_VOTE_BSP_LEN];
	int		plays;
} sv_vote_play_t;

static sv_vote_play_t	sv_vote_plays[KP_VOTE_MAX_MAPS];
static int				sv_vote_play_count = 0;
static char				sv_vote_plays_gamedir[MAX_OSPATH];
static qboolean			sv_vote_plays_loaded = false;
static qboolean			sv_vote_map_counted = false;

static void SV_Vote_LoadMapPlays (void)
{
	const char	*gdir = FS_Gamedir ();
	char		path[MAX_OSPATH];
	FILE		*f;
	char		line[160];

	if (!gdir || !gdir[0])
		return;
	if (sv_vote_plays_loaded && strcmp (sv_vote_plays_gamedir, gdir) == 0)
		return;

	sv_vote_play_count = 0;
	strncpy (sv_vote_plays_gamedir, gdir, sizeof(sv_vote_plays_gamedir) - 1);
	sv_vote_plays_gamedir[sizeof(sv_vote_plays_gamedir) - 1] = 0;
	sv_vote_plays_loaded = true;

	Com_sprintf (path, sizeof(path), "%s/kpx_mapplays.dat", gdir);
	f = fopen (path, "r");
	if (!f)
		return;

	while (fgets (line, sizeof(line), f) && sv_vote_play_count < KP_VOTE_MAX_MAPS)
	{
		char	bsp[KP_VOTE_BSP_LEN];
		int		cnt = 0;
		int		i;
		qboolean found = false;

		if (sscanf (line, "%63s %d", bsp, &cnt) != 2 || cnt <= 0)
			continue;
		for (i = 0; i < sv_vote_play_count; i++)
		{
			if (Q_stricmp (sv_vote_plays[i].bsp, bsp) == 0)
			{
				if (cnt > sv_vote_plays[i].plays)
					sv_vote_plays[i].plays = cnt;
				found = true;
				break;
			}
		}
		if (!found)
		{
			strncpy (sv_vote_plays[sv_vote_play_count].bsp, bsp, KP_VOTE_BSP_LEN - 1);
			sv_vote_plays[sv_vote_play_count].bsp[KP_VOTE_BSP_LEN - 1] = 0;
			sv_vote_plays[sv_vote_play_count].plays = cnt;
			sv_vote_play_count++;
		}
	}
	fclose (f);
}

static void SV_Vote_SaveMapPlays (void)
{
	char	path[MAX_OSPATH];
	FILE	*f;
	int		i;

	if (!sv_vote_plays_loaded || !sv_vote_plays_gamedir[0])
		return;
	Com_sprintf (path, sizeof(path), "%s/kpx_mapplays.dat", sv_vote_plays_gamedir);
	FS_CreatePath (path);
	f = fopen (path, "w");
	if (!f)
		return;
	for (i = 0; i < sv_vote_play_count; i++)
	{
		if (sv_vote_plays[i].bsp[0] && sv_vote_plays[i].plays > 0)
			fprintf (f, "%s %d\n", sv_vote_plays[i].bsp, sv_vote_plays[i].plays);
	}
	fclose (f);
}

static int SV_Vote_GetTotalMapPlays (const char *bsp)
{
	int base = KP_Vote_BaselineMapPlays (bsp);
	int live = 0;
	int i;

	if (!bsp || !bsp[0])
		return 0;
	for (i = 0; i < sv_vote_play_count; i++)
	{
		if (Q_stricmp (sv_vote_plays[i].bsp, bsp) == 0)
		{
			live = sv_vote_plays[i].plays;
			break;
		}
	}
	return base + live;
}

static qboolean SV_Vote_MapNameSafe (const char *name);

static void SV_Vote_RecordMapPlay (const char *mapname)
{
	int	i;

	if (!mapname || !mapname[0] || !SV_Vote_MapNameSafe (mapname))
		return;
	SV_Vote_LoadMapPlays ();
	for (i = 0; i < sv_vote_play_count; i++)
	{
		if (Q_stricmp (sv_vote_plays[i].bsp, mapname) == 0)
		{
			sv_vote_plays[i].plays++;
			SV_Vote_SaveMapPlays ();
			return;
		}
	}
	if (sv_vote_play_count < KP_VOTE_MAX_MAPS)
	{
		strncpy (sv_vote_plays[sv_vote_play_count].bsp, mapname, KP_VOTE_BSP_LEN - 1);
		sv_vote_plays[sv_vote_play_count].bsp[KP_VOTE_BSP_LEN - 1] = 0;
		sv_vote_plays[sv_vote_play_count].plays = 1;
		sv_vote_play_count++;
		SV_Vote_SaveMapPlays ();
	}
}

static void VoteStrCpy (char *dst, const char *src, size_t dst_size)
{
	if (!dst || dst_size == 0)
		return;
	if (!src)
	{
		dst[0] = 0;
		return;
	}
	strncpy (dst, src, dst_size - 1);
	dst[dst_size - 1] = 0;
}

static void SV_Vote_Stuff (client_t *cl, const char *text)
{
	if (!cl || !cl->has_vote_proto || cl->state < cs_connected || !text || !text[0])
		return;
	MSG_BeginWriting (svc_stufftext);
	MSG_WriteString (text);
	SV_AddMessage (cl, true);
}

static void SV_Vote_SendConfig (client_t *cl)
{
	int allow = (sv_allow_vote && sv_allow_vote->intvalue != 0) ? 1 : 0;
	int allow_srv = (allow && sv_allow_vote_server && sv_allow_vote_server->intvalue != 0) ? 1 : 0;
	SV_Vote_Stuff (cl, va ("\x7fp vcfg %d %d\n", allow, allow_srv));
}

static void SV_Vote_BroadcastConfig (void)
{
	int i, max_ci;

	if (!svs.clients || !maxclients)
		return;
	max_ci = maxclients->intvalue;
	for (i = 0; i < max_ci; i++)
		SV_Vote_SendConfig (&svs.clients[i]);
}

static int SV_Vote_IsSpectator (const client_t *cl)
{
	const char *spec_val;
	int dm_on = Cvar_IntValue ("deathmatch");
	int tp_on = Cvar_IntValue ("teamplay");

	if (!cl || cl->state < cs_connected)
		return 0;

	spec_val = Info_ValueForKey (cl->userinfo, "spectator");
	if (spec_val && spec_val[0] && atoi (spec_val) != 0)
		return 1;

	if (cl->edict && cl->edict->client)
	{
		if (tp_on && (svs.game_features & GMF_CLIENTTEAM))
		{
			/* Team assignment is authoritative in teamplay mods (e.g. dead teammates
			 * chasing in Crash have PM_SPECTATOR while still active on team 1 or 2). */
			return (cl->edict->client->team == 0) ? 1 : 0;
		}
		if (dm_on && cl->edict->client->ps.pmove.pm_type == PM_SPECTATOR)
			return 1;
	}
	return 0;
}

static int SV_Vote_MapSortCmp (const void *a, const void *b)
{
	const kp_vote_map_t *ma = (const kp_vote_map_t *)a;
	const kp_vote_map_t *mb = (const kp_vote_map_t *)b;
	return Q_stricmp (ma->bsp, mb->bsp);
}

static qboolean SV_Vote_MapNameSafe (const char *name)
{
	const char *p;
	if (!name || !name[0] || strlen (name) >= KP_VOTE_BSP_LEN)
		return false;
	for (p = name; *p; p++)
	{
		unsigned char c = (unsigned char)*p;
		if (c == '/' || c == '\\' || c == ':' || c == '"' || c == ';' || c == '|' || c == '\t' || c <= ' ')
			return false;
	}
	if (strstr (name, ".."))
		return false;
	return true;
}

static void SV_Vote_SanitizeTitle (char *s)
{
	char *p;
	if (!s)
		return;
	for (p = s; *p; p++)
	{
		if (*p == '\t' || *p == '|' || *p == '\r' || *p == '\n')
			*p = ' ';
	}
}

static void SV_Vote_AddMapEntry (const char *bsp)
{
	int i;
	kp_vote_map_t *m;

	if (sv_vote_map_count >= KP_VOTE_MAX_MAPS || !SV_Vote_MapNameSafe (bsp))
		return;
	for (i = 0; i < sv_vote_map_count; i++)
	{
		if (Q_stricmp (sv_vote_maps[i].bsp, bsp) == 0)
			return;
	}

	m = &sv_vote_maps[sv_vote_map_count];
	memset (m, 0, sizeof(*m));
	VoteStrCpy (m->bsp, bsp, sizeof(m->bsp));
	if (!FS_ReadBspMetaEx (m->bsp, m->title, sizeof(m->title), &m->flags, &m->mtime))
		return;
	SV_Vote_SanitizeTitle (m->title);
	sv_vote_map_count++;
}

static qboolean SV_Vote_LoadExplicitListText (const char *text)
{
	const char *p = text;
	char line[256];
	int added_before = sv_vote_map_count;

	while (p && *p)
	{
		int n = 0;
		char *s, *end;
		char tok[KP_VOTE_BSP_LEN];
		int tn = 0;

		while (*p && *p != '\n' && *p != '\r' && n + 1 < (int)sizeof(line))
			line[n++] = *p++;
		line[n] = 0;
		while (*p == '\n' || *p == '\r')
			p++;

		s = line;
		while (*s == ' ' || *s == '\t')
			s++;
		if (!*s || (s[0] == '/' && s[1] == '/') || s[0] == '#')
			continue;

		end = s;
		while (*end && *end != ' ' && *end != '\t' && *end != ',' && *end != ';' && tn + 1 < (int)sizeof(tok))
			tok[tn++] = *end++;
		tok[tn] = 0;

		if (tn > 4 && Q_stricmp (tok + tn - 4, ".bsp") == 0)
			tok[tn - 4] = 0;

		if (SV_Vote_MapNameSafe (tok))
			SV_Vote_AddMapEntry (tok);
	}

	return (sv_vote_map_count > added_before) ? true : false;
}

static void SV_Vote_AbortScan (void)
{
	int i;

	if (sv_vote_scan_files)
	{
		for (i = 0; i < sv_vote_scan_num - 1; i++)
			free (sv_vote_scan_files[i]);
		free (sv_vote_scan_files);
		sv_vote_scan_files = NULL;
	}
	sv_vote_scan_num = 0;
	sv_vote_scan_pos = 0;
	sv_vote_scan_all_count = 0;
	sv_vote_scan_active = false;
}

static qboolean SV_Vote_CacheMatches (int dm, int tp, const char *gdir, const char *ml_cvar)
{
	return (sv_vote_cache_valid
		&& sv_vote_cache_dm == dm
		&& sv_vote_cache_tp == tp
		&& strcmp (sv_vote_cache_gamedir, gdir) == 0
		&& strcmp (sv_vote_cache_maplist, ml_cvar) == 0) ? true : false;
}

static qboolean SV_Vote_ScanMatches (int dm, int tp, const char *gdir, const char *ml_cvar)
{
	return (sv_vote_scan_active
		&& sv_vote_scan_dm == dm
		&& sv_vote_scan_tp == tp
		&& strcmp (sv_vote_scan_gamedir, gdir) == 0
		&& strcmp (sv_vote_scan_maplist, ml_cvar) == 0) ? true : false;
}

static qboolean SV_Vote_MapMatchesMode (const kp_vote_map_t *m, int dm, int tp, const char *gdir)
{
	return KP_Vote_MapMatchesMode (m, dm, tp, gdir) ? true : false;
}

static void SV_Vote_FinalizeAutoScan (void)
{
	int i;

	sv_vote_map_count = 0;
	for (i = 0; i < sv_vote_scan_all_count && sv_vote_map_count < KP_VOTE_MAX_MAPS; i++)
	{
		if (SV_Vote_MapMatchesMode (&sv_vote_scan_all[i], sv_vote_scan_dm, sv_vote_scan_tp, sv_vote_scan_gamedir))
			sv_vote_maps[sv_vote_map_count++] = sv_vote_scan_all[i];
	}

	if (sv_vote_map_count == 0)
	{
		for (i = 0; i < sv_vote_scan_all_count && sv_vote_map_count < KP_VOTE_MAX_MAPS; i++)
			sv_vote_maps[sv_vote_map_count++] = sv_vote_scan_all[i];
	}

	if (sv_vote_map_count > 1)
		qsort (sv_vote_maps, (size_t)sv_vote_map_count, sizeof(sv_vote_maps[0]), SV_Vote_MapSortCmp);

	sv_vote_cache_dm = sv_vote_scan_dm;
	sv_vote_cache_tp = sv_vote_scan_tp;
	VoteStrCpy (sv_vote_cache_gamedir, sv_vote_scan_gamedir, sizeof(sv_vote_cache_gamedir));
	VoteStrCpy (sv_vote_cache_maplist, sv_vote_scan_maplist, sizeof(sv_vote_cache_maplist));
	sv_vote_cache_valid = true;
	SV_Vote_AbortScan ();
}

static qboolean SV_Vote_TryLoadExplicitLists (int dm, const char *ml_cvar)
{
	qboolean used_explicit = false;

	if (ml_cvar && ml_cvar[0])
	{
		char *buf = NULL;
		if (FS_LoadFile (ml_cvar, (void **)&buf) > 0 && buf)
		{
			used_explicit = SV_Vote_LoadExplicitListText (buf);
			FS_FreeFile (buf);
		}
		else
		{
			const char *p = ml_cvar;
			while (*p)
			{
				char tok[KP_VOTE_BSP_LEN];
				int tn = 0;
				while (*p && (*p == ' ' || *p == ',' || *p == ';'))
					p++;
				while (*p && *p != ' ' && *p != ',' && *p != ';' && tn + 1 < (int)sizeof(tok))
					tok[tn++] = *p++;
				tok[tn] = 0;
				if (tn > 4 && Q_stricmp (tok + tn - 4, ".bsp") == 0)
					tok[tn - 4] = 0;
				if (tok[0])
					SV_Vote_AddMapEntry (tok);
			}
			used_explicit = (sv_vote_map_count > 0) ? true : false;
		}
	}

	if (!used_explicit && dm != 0)
	{
		const char *mod_file = Cvar_VariableString ("custom_map_file");
		char *buf = NULL;

		if (mod_file && mod_file[0] && FS_LoadFile (mod_file, (void **)&buf) > 0 && buf)
		{
			used_explicit = SV_Vote_LoadExplicitListText (buf);
			FS_FreeFile (buf);
		}
		else if (FS_LoadFile ("maplist.txt", (void **)&buf) > 0 && buf)
		{
			used_explicit = SV_Vote_LoadExplicitListText (buf);
			FS_FreeFile (buf);
		}
	}

	return used_explicit;
}

static void SV_Vote_StartMapCache (void)
{
	int dm = Cvar_IntValue ("deathmatch");
	int tp = Cvar_IntValue ("teamplay");
	const char *gdir = FS_Gamedir ();
	const char *ml_cvar = sv_vote_maplist ? sv_vote_maplist->string : "";

	if (SV_Vote_CacheMatches (dm, tp, gdir, ml_cvar))
		return;
	if (SV_Vote_ScanMatches (dm, tp, gdir, ml_cvar))
		return;

	SV_Vote_AbortScan ();
	sv_vote_cache_valid = false;
	sv_vote_map_count = 0;

	if (SV_Vote_TryLoadExplicitLists (dm, ml_cvar))
	{
		if (sv_vote_map_count > 1)
			qsort (sv_vote_maps, (size_t)sv_vote_map_count, sizeof(sv_vote_maps[0]), SV_Vote_MapSortCmp);

		sv_vote_cache_dm = dm;
		sv_vote_cache_tp = tp;
		VoteStrCpy (sv_vote_cache_gamedir, gdir, sizeof(sv_vote_cache_gamedir));
		VoteStrCpy (sv_vote_cache_maplist, ml_cvar, sizeof(sv_vote_cache_maplist));
		sv_vote_cache_valid = true;
		return;
	}

	sv_vote_scan_dm = dm;
	sv_vote_scan_tp = tp;
	VoteStrCpy (sv_vote_scan_gamedir, gdir, sizeof(sv_vote_scan_gamedir));
	VoteStrCpy (sv_vote_scan_maplist, ml_cvar, sizeof(sv_vote_scan_maplist));
	sv_vote_scan_all_count = 0;
	sv_vote_scan_pos = 0;
	sv_vote_scan_files = FS_ListMapsAll (&sv_vote_scan_num);
	sv_vote_scan_active = true;

	if (!sv_vote_scan_files || sv_vote_scan_num <= 1)
		SV_Vote_FinalizeAutoScan ();
}

static void SV_Vote_StepMapScan (void)
{
	int dm, tp, t0, processed = 0;
	const char *gdir, *ml_cvar;

	if (!sv_vote_scan_active)
		return;

	dm = Cvar_IntValue ("deathmatch");
	tp = Cvar_IntValue ("teamplay");
	gdir = FS_Gamedir ();
	ml_cvar = sv_vote_maplist ? sv_vote_maplist->string : "";
	if (!SV_Vote_ScanMatches (dm, tp, gdir, ml_cvar))
	{
		SV_Vote_StartMapCache ();
		return;
	}

	t0 = Sys_Milliseconds ();
	while (sv_vote_scan_pos < sv_vote_scan_num - 1 && sv_vote_scan_all_count < KP_VOTE_MAX_MAPS)
	{
		const char *fn = sv_vote_scan_files[sv_vote_scan_pos++];
		char bsp[KP_VOTE_BSP_LEN];
		size_t len;
		int k, dup = 0;

		if (!fn)
			continue;
		VoteStrCpy (bsp, fn, sizeof(bsp));
		len = strlen (bsp);
		if (len > 4 && Q_stricmp (bsp + len - 4, ".bsp") == 0)
			bsp[len - 4] = 0;
		if (!SV_Vote_MapNameSafe (bsp))
			continue;

		for (k = 0; k < sv_vote_scan_all_count; k++)
		{
			if (Q_stricmp (sv_vote_scan_all[k].bsp, bsp) == 0)
			{
				dup = 1;
				break;
			}
		}
		if (dup)
			continue;

		memset (&sv_vote_scan_all[sv_vote_scan_all_count], 0, sizeof(sv_vote_scan_all[sv_vote_scan_all_count]));
		VoteStrCpy (sv_vote_scan_all[sv_vote_scan_all_count].bsp, bsp, sizeof(sv_vote_scan_all[sv_vote_scan_all_count].bsp));
		if (FS_ReadBspMetaEx (bsp, sv_vote_scan_all[sv_vote_scan_all_count].title,
			sizeof(sv_vote_scan_all[sv_vote_scan_all_count].title), &sv_vote_scan_all[sv_vote_scan_all_count].flags,
			&sv_vote_scan_all[sv_vote_scan_all_count].mtime))
		{
			SV_Vote_SanitizeTitle (sv_vote_scan_all[sv_vote_scan_all_count].title);
			sv_vote_scan_all_count++;
		}

		processed++;
		if (processed >= 64 || (Sys_Milliseconds () - t0) >= 6)
			break;
	}

	if (sv_vote_scan_pos >= sv_vote_scan_num - 1 || sv_vote_scan_all_count >= KP_VOTE_MAX_MAPS)
		SV_Vote_FinalizeAutoScan ();
}

static const kp_vote_map_t *SV_Vote_FindAllowedMap (const char *bsp)
{
	static kp_vote_map_t direct_map;
	int dm = Cvar_IntValue ("deathmatch");
	int tp = Cvar_IntValue ("teamplay");
	const char *gdir = FS_Gamedir ();
	const char *ml_cvar = sv_vote_maplist ? sv_vote_maplist->string : "";
	int i;

	if (!SV_Vote_MapNameSafe (bsp))
		return NULL;

	if (SV_Vote_CacheMatches (dm, tp, gdir, ml_cvar))
	{
		for (i = 0; i < sv_vote_map_count; i++)
		{
			if (Q_stricmp (sv_vote_maps[i].bsp, bsp) == 0)
				return &sv_vote_maps[i];
		}
		return NULL;
	}

	sv_vote_cache_valid = false;
	sv_vote_map_count = 0;
	if (SV_Vote_TryLoadExplicitLists (dm, ml_cvar))
	{
		SV_Vote_AbortScan ();
		if (sv_vote_map_count > 1)
			qsort (sv_vote_maps, (size_t)sv_vote_map_count, sizeof(sv_vote_maps[0]), SV_Vote_MapSortCmp);
		sv_vote_cache_dm = dm;
		sv_vote_cache_tp = tp;
		VoteStrCpy (sv_vote_cache_gamedir, gdir, sizeof(sv_vote_cache_gamedir));
		VoteStrCpy (sv_vote_cache_maplist, ml_cvar, sizeof(sv_vote_cache_maplist));
		sv_vote_cache_valid = true;
		for (i = 0; i < sv_vote_map_count; i++)
		{
			if (Q_stricmp (sv_vote_maps[i].bsp, bsp) == 0)
				return &sv_vote_maps[i];
		}
		return NULL;
	}

	memset (&direct_map, 0, sizeof(direct_map));
	VoteStrCpy (direct_map.bsp, bsp, sizeof(direct_map.bsp));
	if (!FS_ReadBspMetaEx (bsp, direct_map.title, sizeof(direct_map.title), &direct_map.flags, &direct_map.mtime))
		return NULL;
	SV_Vote_SanitizeTitle (direct_map.title);
	if (!SV_Vote_MapMatchesMode (&direct_map, dm, tp, gdir))
		return NULL;
	return &direct_map;
}

static void SV_Vote_PumpMapList (client_t *cl)
{
	int	batches = 0;

	if (!cl || !cl->has_vote_proto || cl->state < cs_spawned || cl->vote_map_cursor < 0)
		return;
	if (sv_allow_vote && sv_allow_vote->intvalue == 0)
	{
		cl->vote_map_cursor = -1;
		return;
	}
	if (cl->lastframe <= 0 || cl->netchan.reliable_length > 0 || cl->netchan.message.cursize >= 128)
		return;

	SV_Vote_StartMapCache ();
	if (sv_vote_scan_active || !sv_vote_cache_valid)
		return;
	SV_Vote_LoadMapPlays ();

	if (cl->vote_map_cursor == 0)
		SV_Vote_Stuff (cl, "\x7fp vml0\n");

	while (cl->vote_map_cursor < sv_vote_map_count && batches < 1)
	{
		char	batch[280];
		int		len;
		int		sent = 0;

		Com_sprintf (batch, sizeof(batch), "\x7fp vmlb ");
		len = (int)strlen (batch);
		while (cl->vote_map_cursor < sv_vote_map_count && sent < 16)
		{
			const kp_vote_map_t *m = &sv_vote_maps[cl->vote_map_cursor];
			char item[KP_VOTE_BSP_LEN + KP_VOTE_TITLE_LEN + 4];
			int ilen;

			Com_sprintf (item, sizeof(item), "%s%s\t%s", sent ? "|" : "", m->bsp, m->title);
			ilen = (int)strlen (item);

			if (len + ilen + 2 >= (int)sizeof(batch))
				break;
			memcpy (batch + len, item, (size_t)ilen);
			len += ilen;
			batch[len] = 0;
			cl->vote_map_cursor++;
			sent++;
		}

		if (sent > 0)
		{
			batch[len++] = '\n';
			batch[len] = 0;
			SV_Vote_Stuff (cl, batch);
			batches++;
		}
		else
			break;
	}

	/* Phase 2: stream map play counts (demo baseline + live) and BSP timestamps
	   ("\x7fp vmp bsp=plays[,mtime]|...") for Popular and Date sorts (backwards-compatible with older clients). */
	while (cl->vote_map_cursor >= sv_vote_map_count
		&& cl->vote_map_cursor < sv_vote_map_count * 2
		&& batches < 1)
	{
		char	batch[280];
		int		len;
		int		sent = 0;

		Com_sprintf (batch, sizeof(batch), "\x7fp vmp ");
		len = (int)strlen (batch);
		while (cl->vote_map_cursor < sv_vote_map_count * 2 && sent < 16)
		{
			const kp_vote_map_t *m = &sv_vote_maps[cl->vote_map_cursor - sv_vote_map_count];
			int total_plays = SV_Vote_GetTotalMapPlays (m->bsp);
			char item[KP_VOTE_BSP_LEN + 32];
			int ilen;

			if (!m->bsp[0] || (total_plays <= 0 && m->mtime == 0u))
			{
				cl->vote_map_cursor++;
				continue;
			}
			if (m->mtime > 0u)
				Com_sprintf (item, sizeof(item), "%s%s=%d,%u", sent ? "|" : "", m->bsp, total_plays, m->mtime);
			else
				Com_sprintf (item, sizeof(item), "%s%s=%d", sent ? "|" : "", m->bsp, total_plays);
			ilen = (int)strlen (item);

			if (len + ilen + 2 >= (int)sizeof(batch))
				break;
			memcpy (batch + len, item, (size_t)ilen);
			len += ilen;
			batch[len] = 0;
			cl->vote_map_cursor++;
			sent++;
		}

		if (sent > 0)
		{
			batch[len++] = '\n';
			batch[len] = 0;
			SV_Vote_Stuff (cl, batch);
			batches++;
		}
		else
			break;
	}

	if (cl->vote_map_cursor >= sv_vote_map_count * 2)
	{
		SV_Vote_Stuff (cl, "\x7fp vml1\n");
		cl->vote_map_cursor = -1;
	}
}

static void SV_Vote_BroadcastState (int status_override, const kp_vote_tally_t *tally)
{
	int i, max_ci;
	int msec_left = 0;
	int status = status_override;

	if (!svs.clients || !maxclients || !tally)
		return;

	if (status == KP_VSTAT_ACTIVE)
	{
		msec_left = sv_vote.duration_ms - (svs.realtime - sv_vote.start_ms);
		if (msec_left < 0)
			msec_left = 0;
	}
	else if (status == KP_VSTAT_PASSED && sv_vote.kind == KP_VKIND_SERVER)
	{
		msec_left = KP_VOTE_MOVE_DELAY_MS;
	}

	max_ci = maxclients->intvalue;
	for (i = 0; i < max_ci; i++)
	{
		client_t *cl = &svs.clients[i];
		int my_choice;
		int total_ms = (status == KP_VSTAT_PASSED && sv_vote.kind == KP_VKIND_SERVER)
			? KP_VOTE_MOVE_DELAY_MS
			: sv_vote.duration_ms;

		if (!cl->has_vote_proto || cl->state < cs_connected)
			continue;

		my_choice = (i < KP_VOTE_MAX_VOTERS) ? sv_vote.choices[i] : KP_VOTE_NONE;
		SV_Vote_Stuff (cl, va ("\x7fp vst %d %d %d %d %d %d %d %d %d %d %s\n",
			status,
			tally->yes_count,
			tally->no_count,
			tally->abstain_count,
			tally->needed,
			tally->score,
			tally->unvoted_count,
			msec_left,
			total_ms,
			my_choice,
			sv_vote.desc));
	}
}

static void SV_Vote_MoveAllClients (const char *addr)
{
	int i, max_ci;
	char stuff[128];

	if (!svs.clients || !maxclients || !KP_Vote_ServerAddrSafe (addr))
		return;

	Com_sprintf (stuff, sizeof(stuff), "connect %s\n", addr);
	max_ci = maxclients->intvalue;
	for (i = max_ci - 1; i >= 0; i--)
	{
		client_t *cl = &svs.clients[i];
		if (cl->state < cs_connected)
			continue;
		MSG_BeginWriting (svc_stufftext);
		MSG_WriteString (stuff);
		SV_AddMessage (cl, true);
	}
}

static void SV_Vote_ExecuteAction (void)
{
	char cmd[256];

	switch (sv_vote.kind)
	{
	case KP_VKIND_MAP:
		if (SV_Vote_MapNameSafe (sv_vote.arg))
		{
			if (Cvar_IntValue ("deathmatch") != 0)
				Com_sprintf (cmd, sizeof(cmd), "gamemap \"%s\"\n", sv_vote.arg);
			else
				Com_sprintf (cmd, sizeof(cmd), "map \"%s\"\n", sv_vote.arg);
			Cbuf_AddText (cmd);
		}
		break;

	case KP_VKIND_KICK:
		if (svs.clients && maxclients && sv_vote.kick_slot >= 0 && sv_vote.kick_slot < maxclients->intvalue)
		{
			client_t *target = &svs.clients[sv_vote.kick_slot];
			if (target->state >= cs_connected)
			{
				SV_BroadcastPrintf (PRINT_HIGH, "%s was kicked by vote.\n", target->name);
				SV_DropClient (target, true);
			}
		}
		break;

	case KP_VKIND_RESTART:
		if (sv.name[0])
		{
			if (Cvar_IntValue ("deathmatch") != 0)
				Com_sprintf (cmd, sizeof(cmd), "gamemap \"%s\"\n", sv.name);
			else
				Com_sprintf (cmd, sizeof(cmd), "map \"%s\"\n", sv.name);
			Cbuf_AddText (cmd);
		}
		break;

	case KP_VKIND_SERVER:
		if (KP_Vote_ServerAddrSafe (sv_vote.arg))
		{
			sv_vote.pending_move = true;
			sv_vote.pending_move_ms = svs.realtime + KP_VOTE_MOVE_DELAY_MS;
			VoteStrCpy (sv_vote.pending_move_addr, sv_vote.arg, sizeof(sv_vote.pending_move_addr));
			VoteStrCpy (sv_vote.pending_move_desc, sv_vote.desc, sizeof(sv_vote.pending_move_desc));
			SV_BroadcastPrintf (PRINT_HIGH, "Moving all players to %s in %d seconds...\n",
				sv_vote.pending_move_addr, (KP_VOTE_MOVE_DELAY_MS + 999) / 1000);
		}
		break;

	case KP_VKIND_CVAR:
		if (KP_Vote_IsSafeServerCvar (sv_vote.arg, sv_vote.arg2))
		{
			cvar_t *cv = Cvar_FindVar (sv_vote.arg);
			qboolean allow_latch = (Q_stricmp (sv_vote.arg, "dm_realmode") == 0) ? true : false;
			if (cv && ((cv->flags & CVAR_NOSET) || ((cv->flags & CVAR_LATCH) && !allow_latch)))
				break;
			Cvar_Set (sv_vote.arg, sv_vote.arg2);
			if (Q_stricmp (sv_vote.arg, "sv_reload_cancel") == 0)
				Cvar_Set ("g_weapon_cancel", sv_vote.arg2);
			else if (Q_stricmp (sv_vote.arg, "g_weapon_cancel") == 0)
				Cvar_Set ("sv_reload_cancel", sv_vote.arg2);
			if (Q_stricmp (sv_vote.arg, "sv_auto_balance") == 0)
			{
				int abm = atoi (sv_vote.arg2);
				const char *mname = (abm <= 0) ? "OFF" : ((abm >= 2) ? "PER ROUND" : "PER MAP");
				SV_BroadcastPrintf (PRINT_HIGH, "Server setting updated by vote: Auto-Balance Teams = %s (sv_auto_balance %s)\n",
					mname, sv_vote.arg2);
			}
			else if (Q_stricmp (sv_vote.arg, "crash_pointblank_2x") == 0)
			{
				int pbm = KP_Vote_PointBlankModeFromInt (atoi (sv_vote.arg2));
				SV_BroadcastPrintf (PRINT_HIGH, "Server setting updated by vote: 2x Point Blank Damage = %s (crash_pointblank_2x %s)\n",
					KP_Vote_PointBlankModeLabel (pbm), sv_vote.arg2);
			}
			else if (Q_stricmp (sv_vote.arg, "crash_melee_50") == 0)
			{
				int on = (atoi (sv_vote.arg2) != 0);
				SV_BroadcastPrintf (PRINT_HIGH, "Server setting updated by vote: Increased Melee Damage = %s (crash_melee_50 %s)\n",
					on ? "ON" : "OFF", sv_vote.arg2);
			}
			else if (Q_stricmp (sv_vote.arg, "crash_backstab") == 0)
			{
				int on = (atoi (sv_vote.arg2) != 0);
				SV_BroadcastPrintf (PRINT_HIGH, "Server setting updated by vote: Backstab = %s (crash_backstab %s)\n",
					on ? "ON" : "OFF", sv_vote.arg2);
			}
			else
			{
				SV_BroadcastPrintf (PRINT_HIGH, "Server setting updated by vote: %s = %s%s\n",
					sv_vote.arg, sv_vote.arg2, (cv && (cv->flags & CVAR_LATCH)) ? " (takes effect next map)" : "");
			}
		}
		break;
	}
}

static void SV_Vote_BuildVoters (kp_vote_voter_t *voters, int max_ci)
{
	int i;

	memset (voters, 0, sizeof(voters[0]) * (size_t)max_ci);
	if (!svs.clients)
		return;

	for (i = 0; i < max_ci; i++)
	{
		client_t *cl = &svs.clients[i];
		if ((cl->state == cs_spawned || cl->state == cs_connected)
			&& (cl->name[0] & 0x7f) != '+')
		{
			voters[i].connected = 1;
			voters[i].is_spec = SV_Vote_IsSpectator (cl);
			voters[i].choice = sv_vote.choices[i];
		}
	}
}

static void SV_Vote_Evaluate (void)
{
	kp_vote_voter_t	voters[KP_VOTE_MAX_VOTERS];
	kp_vote_tally_t	tally;
	int max_ci;

	if (!sv_vote.active || !svs.clients || !maxclients)
		return;

	max_ci = maxclients->intvalue;
	if (max_ci > KP_VOTE_MAX_VOTERS)
		max_ci = KP_VOTE_MAX_VOTERS;

	SV_Vote_BuildVoters (voters, max_ci);
	KP_Vote_ComputeTally (voters, max_ci, &tally);

	sv_vote.last_active_players = tally.active_players;
	sv_vote.last_spec_players = tally.spec_players;

	if (tally.status == KP_VSTAT_PASSED)
	{
		SV_BroadcastPrintf (PRINT_HIGH, "Vote PASSED (%d Yes, %d No): %s\n",
			tally.yes_count, tally.no_count, sv_vote.desc);
		SV_Vote_BroadcastState (KP_VSTAT_PASSED, &tally);
		sv_vote.active = false;
		SV_Vote_ExecuteAction ();
		return;
	}

	if (tally.status == KP_VSTAT_FAILED)
	{
		SV_BroadcastPrintf (PRINT_HIGH, "Vote FAILED (%d Yes, %d No): %s\n",
			tally.yes_count, tally.no_count, sv_vote.desc);
		SV_Vote_BroadcastState (KP_VSTAT_FAILED, &tally);
		sv_vote.active = false;
		return;
	}

	SV_Vote_BroadcastState (KP_VSTAT_ACTIVE, &tally);
}

static void SV_Vote_BroadcastCall (const client_t *caller)
{
	int i, max_ci;

	if (!caller || !svs.clients || !maxclients)
		return;

	Com_Printf ("%s called a vote: %s\n", LOG_SERVER, caller->name, sv_vote.desc);

	max_ci = maxclients->intvalue;
	for (i = 0; i < max_ci; i++)
	{
		client_t *cl = &svs.clients[i];
		if (cl->state < cs_connected)
			continue;
		if (cl->has_vote_proto)
			SV_ClientPrintf (cl, PRINT_HIGH, "%s called a vote: %s (F1 Yes / F2 No / F3 Abstain)\n",
				caller->name, sv_vote.desc);
		else
			SV_ClientPrintf (cl, PRINT_HIGH, "%s called a vote: %s (console: yes / no / abstain)\n",
				caller->name, sv_vote.desc);
	}
}

static int SV_Vote_ResolveKickTarget (const char *arg)
{
	int i, max_ci;
	int all_digits = 1;
	int sub_match = -1;
	int sub_count = 0;
	const char *p;

	if (!arg || !arg[0] || !svs.clients || !maxclients)
		return -1;

	max_ci = maxclients->intvalue;
	for (p = arg; *p; p++)
	{
		if (*p < '0' || *p > '9')
		{
			all_digits = 0;
			break;
		}
	}
	if (all_digits)
	{
		int slot = atoi (arg);
		if (slot >= 0 && slot < max_ci && svs.clients[slot].state >= cs_connected)
			return slot;
		return -1;
	}

	for (i = 0; i < max_ci; i++)
	{
		if (svs.clients[i].state >= cs_connected && Q_stricmp (svs.clients[i].name, arg) == 0)
			return i;
	}

	{
		size_t alen = strlen (arg);
		for (i = 0; i < max_ci; i++)
		{
			const char *n;
			if (svs.clients[i].state < cs_connected)
				continue;
			for (n = svs.clients[i].name; *n; n++)
			{
				size_t k = 0;
				while (k < alen && n[k] && tolower ((unsigned char)n[k]) == tolower ((unsigned char)arg[k]))
					k++;
				if (k == alen)
				{
					sub_match = i;
					sub_count++;
					break;
				}
			}
		}
	}
	return (sub_count == 1) ? sub_match : -1;
}

static void SV_Vote_JoinArgs (int start_arg, char *out, size_t out_size)
{
	int a;

	if (!out || out_size == 0)
		return;
	out[0] = 0;
	for (a = start_arg; a < Cmd_Argc (); a++)
	{
		const char *tok = Cmd_Argv (a);
		size_t cur = strlen (out);
		size_t tlen = strlen (tok);
		if (cur > 0 && cur + 2 < out_size)
		{
			out[cur++] = ' ';
			out[cur] = 0;
		}
		if (cur + tlen + 1 >= out_size)
			break;
		memcpy (out + cur, tok, tlen + 1);
	}
}

static void SV_Vote_Call (client_t *caller, int kind, const char *arg, const char *label)
{
	int caller_slot;
	int dur_sec;

	if (!caller || !svs.clients || !maxclients)
		return;

	if (!sv_allow_vote || !sv_allow_vote->intvalue)
	{
		SV_ClientPrintf (caller, PRINT_HIGH, "Voting is disabled on this server.\n");
		return;
	}

	if (sv_vote.pending_move)
	{
		SV_ClientPrintf (caller, PRINT_HIGH, "A server move is already in progress.\n");
		return;
	}

	if (sv_vote.active)
	{
		SV_ClientPrintf (caller, PRINT_HIGH, "A vote is already in progress.\n");
		return;
	}

	caller_slot = (int)(caller - svs.clients);
	if (caller_slot < 0 || caller_slot >= KP_VOTE_MAX_VOTERS)
		return;

	memset (&sv_vote, 0, sizeof(sv_vote));
	sv_vote.kind = kind;
	sv_vote.caller_slot = caller_slot;
	sv_vote.kick_slot = -1;

	if (kind == KP_VKIND_MAP)
	{
		const kp_vote_map_t *m = SV_Vote_FindAllowedMap (arg);
		if (!m)
		{
			SV_ClientPrintf (caller, PRINT_HIGH, "Map '%s' is not allowed in this gamemode.\n", arg ? arg : "");
			return;
		}
		VoteStrCpy (sv_vote.arg, m->bsp, sizeof(sv_vote.arg));
		if (m->title[0])
			Com_sprintf (sv_vote.desc, sizeof(sv_vote.desc), "Change map: %s (%s)", m->bsp, m->title);
		else
			Com_sprintf (sv_vote.desc, sizeof(sv_vote.desc), "Change map: %s", m->bsp);
	}
	else if (kind == KP_VKIND_KICK)
	{
		int slot = SV_Vote_ResolveKickTarget (arg);
		int max_ci = maxclients->intvalue;
		client_t *target;

		if (slot < 0 || slot >= max_ci || svs.clients[slot].state < cs_connected)
		{
			SV_ClientPrintf (caller, PRINT_HIGH, "Invalid player to kick.\n");
			return;
		}
		target = &svs.clients[slot];
		sv_vote.kick_slot = slot;
		VoteStrCpy (sv_vote.arg, target->name, sizeof(sv_vote.arg));
		Com_sprintf (sv_vote.desc, sizeof(sv_vote.desc), "Kick player: %s", target->name);
	}
	else if (kind == KP_VKIND_RESTART)
	{
		VoteStrCpy (sv_vote.arg, sv.name, sizeof(sv_vote.arg));
		Com_sprintf (sv_vote.desc, sizeof(sv_vote.desc), "Restart map: %s", sv.name[0] ? sv.name : "current");
	}
	else if (kind == KP_VKIND_SERVER)
	{
		netadr_t adr;
		char clean_label[KP_VOTE_SERVER_NAME_LEN];

		if (!sv_allow_vote_server || !sv_allow_vote_server->intvalue)
		{
			SV_ClientPrintf (caller, PRINT_HIGH, "Server-move voting is disabled on this server.\n");
			return;
		}
		if (!KP_Vote_ServerAddrSafe (arg) || !NET_StringToAdr (arg, &adr)
			|| adr.type == NA_BROADCAST)
		{
			SV_ClientPrintf (caller, PRINT_HIGH, "Invalid server address '%s'.\n", arg ? arg : "");
			return;
		}

		VoteStrCpy (sv_vote.arg, arg, sizeof(sv_vote.arg));
		KP_Vote_SanitizeText (label, clean_label, sizeof(clean_label));
		if (clean_label[0] && Q_stricmp (clean_label, arg) != 0)
			Com_sprintf (sv_vote.desc, sizeof(sv_vote.desc), "Move server: %s (%s)", clean_label, arg);
		else
			Com_sprintf (sv_vote.desc, sizeof(sv_vote.desc), "Move server: %s", arg);
	}
	else if (kind == KP_VKIND_CVAR)
	{
		cvar_t *cv;
		const char *val_use = label;
		if (!KP_Vote_IsSafeServerCvar (arg, label))
		{
			SV_ClientPrintf (caller, PRINT_HIGH, "Server setting '%s' cannot be changed by vote.\n", arg ? arg : "");
			return;
		}
		cv = Cvar_FindVar (arg);
		if (cv && ((cv->flags & CVAR_NOSET) || ((cv->flags & CVAR_LATCH) && Q_stricmp (arg, "dm_realmode") != 0)))
		{
			SV_ClientPrintf (caller, PRINT_HIGH, "Server setting '%s' is locked on this server.\n", arg);
			return;
		}
		if (Q_stricmp (arg, "sv_auto_balance") == 0)
		{
			int mode = KP_Vote_ParseAutoBalValue (label);
			if (mode < 0)
			{
				SV_ClientPrintf (caller, PRINT_HIGH, "Invalid sv_auto_balance mode '%s' (use 0=Off, 1=Per Map, 2=Per Round).\n", label);
				return;
			}
			VoteStrCpy (sv_vote.arg, arg, sizeof(sv_vote.arg));
			VoteStrCpy (sv_vote.arg2, KP_Vote_AutoBalModeArg (mode), sizeof(sv_vote.arg2));
			Com_sprintf (sv_vote.desc, sizeof(sv_vote.desc), "Auto-Balance Teams: %s",
				(mode == 0) ? "OFF" : ((mode == 1) ? "PER MAP" : "PER ROUND"));
		}
		else if (Q_stricmp (arg, "crash_pointblank_2x") == 0)
		{
			int mode = KP_Vote_ParsePointBlankValue (label);
			if (mode < 0)
			{
				SV_ClientPrintf (caller, PRINT_HIGH, "Invalid crash_pointblank_2x mode '%s' (use 0=Off, 1=Shotgun, 2=All).\n", label);
				return;
			}
			VoteStrCpy (sv_vote.arg, arg, sizeof(sv_vote.arg));
			VoteStrCpy (sv_vote.arg2, KP_Vote_PointBlankModeArg (mode), sizeof(sv_vote.arg2));
			Com_sprintf (sv_vote.desc, sizeof(sv_vote.desc), "2x Point Blank Damage: %s",
				KP_Vote_PointBlankModeLabel (mode));
		}
		else if (Q_stricmp (arg, "crash_melee_50") == 0 || Q_stricmp (arg, "crash_backstab") == 0)
		{
			int on = -1;
			if (Q_stricmp (label, "0") == 0 || Q_stricmp (label, "off") == 0)
				on = 0;
			else if (Q_stricmp (label, "1") == 0 || Q_stricmp (label, "on") == 0)
				on = 1;
			if (on < 0)
			{
				SV_ClientPrintf (caller, PRINT_HIGH, "Invalid %s value '%s' (use 0=Off, 1=On).\n", arg, label);
				return;
			}
			VoteStrCpy (sv_vote.arg, arg, sizeof(sv_vote.arg));
			VoteStrCpy (sv_vote.arg2, on ? "1" : "0", sizeof(sv_vote.arg2));
			Com_sprintf (sv_vote.desc, sizeof(sv_vote.desc), "%s: %s",
				(Q_stricmp (arg, "crash_melee_50") == 0) ? "Increased Melee Damage" : "Backstab",
				on ? "ON" : "OFF");
		}
		else
		{
			VoteStrCpy (sv_vote.arg, arg, sizeof(sv_vote.arg));
			VoteStrCpy (sv_vote.arg2, val_use, sizeof(sv_vote.arg2));
			Com_sprintf (sv_vote.desc, sizeof(sv_vote.desc), "Set %s = %s", sv_vote.arg, sv_vote.arg2);
		}
	}
	else
	{
		return;
	}

	dur_sec = sv_vote_duration ? sv_vote_duration->intvalue : 30;
	if (dur_sec < 10)
		dur_sec = 10;
	else if (dur_sec > 120)
		dur_sec = 120;

	sv_vote.active = true;
	sv_vote.start_ms = svs.realtime;
	sv_vote.duration_ms = dur_sec * 1000;
	sv_vote.choices[caller_slot] = KP_VOTE_YES;

	SV_Vote_BroadcastCall (caller);
	SV_Vote_Evaluate ();
}

static void SV_Vote_Cast (client_t *voter, int choice)
{
	int slot;

	if (!voter || !svs.clients)
		return;
	if (!sv_vote.active)
	{
		SV_ClientPrintf (voter, PRINT_HIGH, "No vote is currently active.\n");
		return;
	}
	if (choice != KP_VOTE_YES && choice != KP_VOTE_NO && choice != KP_VOTE_ABSTAIN)
		return;

	slot = (int)(voter - svs.clients);
	if (slot < 0 || slot >= KP_VOTE_MAX_VOTERS)
		return;
	if (sv_vote.choices[slot] != KP_VOTE_NONE)
	{
		SV_ClientPrintf (voter, PRINT_HIGH, "You have already voted.\n");
		return;
	}

	sv_vote.choices[slot] = choice;
	SV_Vote_Evaluate ();
}

void SV_Vote_Init (void)
{
	sv_allow_vote = Cvar_Get ("sv_allow_vote", "1", CVAR_ARCHIVE);
	sv_allow_vote_server = Cvar_Get ("sv_allow_vote_server", "1", CVAR_ARCHIVE);
	sv_vote_duration = Cvar_Get ("sv_vote_duration", "30", CVAR_ARCHIVE);
	sv_vote_maplist = Cvar_Get ("sv_vote_maplist", "", CVAR_ARCHIVE);
	SV_Vote_Reset ();
}

void SV_Vote_Reset (void)
{
	memset (&sv_vote, 0, sizeof(sv_vote));
	sv_vote_map_counted = false;
	if (sv_vote_scan_active)
		SV_Vote_AbortScan ();
}

void SV_Vote_ClientBegin (client_t *cl)
{
	if (!cl)
		return;

	cl->vote_map_cursor = -1;
	if (!cl->has_vote_proto)
		return;

	SV_Vote_SendConfig (cl);
	if (sv_vote.active)
		SV_Vote_Evaluate ();
}

void SV_Vote_ClientDrop (client_t *cl)
{
	int slot;

	if (!cl || !svs.clients)
		return;
	cl->has_vote_proto = false;
	cl->vote_map_cursor = -1;

	slot = (int)(cl - svs.clients);
	if (slot >= 0 && slot < KP_VOTE_MAX_VOTERS)
		sv_vote.choices[slot] = KP_VOTE_NONE;

	if (sv_vote.active)
		SV_Vote_Evaluate ();
}

void SV_Vote_Frame (void)
{
	int i, max_ci;

	if (!svs.clients || !maxclients)
		return;

	if ((sv_allow_vote && sv_allow_vote->modified)
		|| (sv_allow_vote_server && sv_allow_vote_server->modified))
	{
		if (sv_allow_vote)
			sv_allow_vote->modified = false;
		if (sv_allow_vote_server)
			sv_allow_vote_server->modified = false;
		SV_Vote_BroadcastConfig ();
	}

	SV_Vote_StepMapScan ();

	max_ci = maxclients->intvalue;

	/* Count this map load once when at least one human (non-'+'-bot) player is spawned */
	if (!sv_vote_map_counted && sv.state == ss_game && sv.name[0])
	{
		for (i = 0; i < max_ci; i++)
		{
			const client_t *c = &svs.clients[i];
			if (c->state == cs_spawned && !(c->name[0] == '+' && c->name[1] != 0))
			{
				sv_vote_map_counted = true;
				SV_Vote_RecordMapPlay (sv.name);
				break;
			}
		}
	}

	for (i = 0; i < max_ci; i++)
	{
		if (svs.clients[i].vote_map_cursor >= 0)
			SV_Vote_PumpMapList (&svs.clients[i]);
	}

	if (sv_vote.pending_move)
	{
		if (svs.realtime >= sv_vote.pending_move_ms)
		{
			char addr[KP_VOTE_ADDR_LEN];
			VoteStrCpy (addr, sv_vote.pending_move_addr, sizeof(addr));
			sv_vote.pending_move = false;
			SV_BroadcastPrintf (PRINT_HIGH, "Moving all players to %s...\n", addr);
			SV_Vote_MoveAllClients (addr);
		}
		return;
	}

	if (!sv_vote.active)
		return;

	if (svs.realtime - sv_vote.start_ms >= sv_vote.duration_ms)
	{
		kp_vote_voter_t voters[KP_VOTE_MAX_VOTERS];
		kp_vote_tally_t tally;
		int mc = max_ci > KP_VOTE_MAX_VOTERS ? KP_VOTE_MAX_VOTERS : max_ci;

		SV_Vote_BuildVoters (voters, mc);
		KP_Vote_ComputeTally (voters, mc, &tally);
		SV_BroadcastPrintf (PRINT_HIGH, "Vote timed out (%d Yes, %d No): %s\n",
			tally.yes_count, tally.no_count, sv_vote.desc);
		SV_Vote_BroadcastState (KP_VSTAT_TIMEOUT, &tally);
		sv_vote.active = false;
		return;
	}

	{
		int act = 0, spec = 0;
		for (i = 0; i < max_ci; i++)
		{
			if ((svs.clients[i].state == cs_spawned || svs.clients[i].state == cs_connected)
				&& (svs.clients[i].name[0] & 0x7f) != '+')
			{
				if (SV_Vote_IsSpectator (&svs.clients[i]))
					spec++;
				else
					act++;
			}
		}
		if (act != sv_vote.last_active_players || spec != sv_vote.last_spec_players)
			SV_Vote_Evaluate ();
	}
}

qboolean SV_Vote_HandlePatchCmd (client_t *cl)
{
	const char *sub;

	if (!cl || Cmd_Argc () < 2)
		return false;

	sub = Cmd_Argv (1);
	if (strcmp (sub, "vmaps") == 0)
	{
		cl->has_vote_proto = true;
		SV_Vote_SendConfig (cl);
		cl->vote_map_cursor = 0;
		return true;
	}
	if (strcmp (sub, "vcall") == 0 && Cmd_Argc () >= 3)
	{
		const char *kind = Cmd_Argv (2);
		const char *arg = (Cmd_Argc () >= 4) ? Cmd_Argv (3) : "";

		cl->has_vote_proto = true;
		if (Q_stricmp (kind, "map") == 0)
			SV_Vote_Call (cl, KP_VKIND_MAP, arg, NULL);
		else if (Q_stricmp (kind, "kick") == 0)
			SV_Vote_Call (cl, KP_VKIND_KICK, arg, NULL);
		else if (Q_stricmp (kind, "restart") == 0)
			SV_Vote_Call (cl, KP_VKIND_RESTART, "", NULL);
		else if (Q_stricmp (kind, "server") == 0)
		{
			char label[KP_VOTE_SERVER_NAME_LEN];
			SV_Vote_JoinArgs (4, label, sizeof(label));
			SV_Vote_Call (cl, KP_VKIND_SERVER, arg, label);
		}
		else if ((Q_stricmp (kind, "cvar") == 0 || Q_stricmp (kind, "set") == 0) && Cmd_Argc () >= 5)
		{
			char val[64];
			SV_Vote_JoinArgs (4, val, sizeof(val));
			SV_Vote_Call (cl, KP_VKIND_CVAR, arg, val);
		}
		return true;
	}
	if (strcmp (sub, "vcast") == 0 && Cmd_Argc () >= 3)
	{
		const char *val = Cmd_Argv (2);
		if (Q_stricmp (val, "yes") == 0)
			SV_Vote_Cast (cl, KP_VOTE_YES);
		else if (Q_stricmp (val, "no") == 0)
			SV_Vote_Cast (cl, KP_VOTE_NO);
		else if (Q_stricmp (val, "abstain") == 0)
			SV_Vote_Cast (cl, KP_VOTE_ABSTAIN);
		return true;
	}
	return false;
}

qboolean SV_Vote_HandleClientCmd (client_t *cl)
{
	const char *cmd;

	if (!cl || Cmd_Argc () < 1)
		return false;

	cmd = Cmd_Argv (0);

	if (sv_vote.active)
	{
		if (Q_stricmp (cmd, "yes") == 0)
		{
			SV_Vote_Cast (cl, KP_VOTE_YES);
			return true;
		}
		if (Q_stricmp (cmd, "no") == 0)
		{
			SV_Vote_Cast (cl, KP_VOTE_NO);
			return true;
		}
		if (Q_stricmp (cmd, "abstain") == 0)
		{
			SV_Vote_Cast (cl, KP_VOTE_ABSTAIN);
			return true;
		}
		if (Q_stricmp (cmd, "vote") == 0 && Cmd_Argc () >= 2)
		{
			const char *v = Cmd_Argv (1);
			if (Q_stricmp (v, "yes") == 0)
			{
				SV_Vote_Cast (cl, KP_VOTE_YES);
				return true;
			}
			if (Q_stricmp (v, "no") == 0)
			{
				SV_Vote_Cast (cl, KP_VOTE_NO);
				return true;
			}
			if (Q_stricmp (v, "abstain") == 0)
			{
				SV_Vote_Cast (cl, KP_VOTE_ABSTAIN);
				return true;
			}
		}
	}

	if (Q_stricmp (cmd, "votemap") == 0)
	{
		if (Cmd_Argc () < 2)
		{
			SV_ClientPrintf (cl, PRINT_HIGH, "Usage: votemap <mapname>\n");
			return true;
		}
		SV_Vote_Call (cl, KP_VKIND_MAP, Cmd_Argv (1), NULL);
		return true;
	}
	if (Q_stricmp (cmd, "voteserver") == 0 || Q_stricmp (cmd, "votemove") == 0)
	{
		char label[KP_VOTE_SERVER_NAME_LEN];
		if (Cmd_Argc () < 2)
		{
			SV_ClientPrintf (cl, PRINT_HIGH, "Usage: voteserver <address:port> [name]\n");
			return true;
		}
		SV_Vote_JoinArgs (2, label, sizeof(label));
		SV_Vote_Call (cl, KP_VKIND_SERVER, Cmd_Argv (1), label);
		return true;
	}
	if (Q_stricmp (cmd, "votekick") == 0)
	{
		char target[64];
		if (Cmd_Argc () < 2)
		{
			SV_ClientPrintf (cl, PRINT_HIGH, "Usage: votekick <slot or player name>\n");
			return true;
		}
		SV_Vote_JoinArgs (1, target, sizeof(target));
		SV_Vote_Call (cl, KP_VKIND_KICK, target, NULL);
		return true;
	}
	if (Q_stricmp (cmd, "voterestart") == 0)
	{
		SV_Vote_Call (cl, KP_VKIND_RESTART, "", NULL);
		return true;
	}
	if (Q_stricmp (cmd, "voteset") == 0 || Q_stricmp (cmd, "votecvar") == 0)
	{
		char val[64];
		if (Cmd_Argc () < 3)
		{
			SV_ClientPrintf (cl, PRINT_HIGH, "Usage: voteset <cvar> <value>\n");
			return true;
		}
		SV_Vote_JoinArgs (2, val, sizeof(val));
		SV_Vote_Call (cl, KP_VKIND_CVAR, Cmd_Argv (1), val);
		return true;
	}
	if (Q_stricmp (cmd, "vote") == 0 && Cmd_Argc () >= 4
		&& (Q_stricmp (Cmd_Argv (1), "set") == 0 || Q_stricmp (Cmd_Argv (1), "cvar") == 0))
	{
		char val[64];
		SV_Vote_JoinArgs (3, val, sizeof(val));
		SV_Vote_Call (cl, KP_VKIND_CVAR, Cmd_Argv (2), val);
		return true;
	}
	if (Q_stricmp (cmd, "callvote") == 0)
	{
		const char *kind;
		if (Cmd_Argc () < 2)
		{
			SV_ClientPrintf (cl, PRINT_HIGH, "Usage: callvote <map <name> | server <addr:port> [name] | kick <player> | restart | set <cvar> <value>>\n");
			return true;
		}
		kind = Cmd_Argv (1);
		if (Q_stricmp (kind, "map") == 0 && Cmd_Argc () >= 3)
			SV_Vote_Call (cl, KP_VKIND_MAP, Cmd_Argv (2), NULL);
		else if ((Q_stricmp (kind, "server") == 0 || Q_stricmp (kind, "move") == 0) && Cmd_Argc () >= 3)
		{
			char label[KP_VOTE_SERVER_NAME_LEN];
			SV_Vote_JoinArgs (3, label, sizeof(label));
			SV_Vote_Call (cl, KP_VKIND_SERVER, Cmd_Argv (2), label);
		}
		else if (Q_stricmp (kind, "kick") == 0 && Cmd_Argc () >= 3)
		{
			char target[64];
			SV_Vote_JoinArgs (2, target, sizeof(target));
			SV_Vote_Call (cl, KP_VKIND_KICK, target, NULL);
		}
		else if (Q_stricmp (kind, "restart") == 0)
			SV_Vote_Call (cl, KP_VKIND_RESTART, "", NULL);
		else if ((Q_stricmp (kind, "set") == 0 || Q_stricmp (kind, "cvar") == 0) && Cmd_Argc () >= 4)
		{
			char val[64];
			SV_Vote_JoinArgs (3, val, sizeof(val));
			SV_Vote_Call (cl, KP_VKIND_CVAR, Cmd_Argv (2), val);
		}
		else
			SV_ClientPrintf (cl, PRINT_HIGH, "Usage: callvote <map <name> | server <addr:port> [name] | kick <player> | restart | set <cvar> <value>>\n");
		return true;
	}

	return false;
}

#endif /* KINGPIN */
