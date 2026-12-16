// Based on Unlagged by Neil Toronto. Adapted and modified for Kingpin/Q2 by Monkey Harris.

#include "server.h"

void AntiLag_Update()
{
	int i, head;
	client_t *client;

	for (i = 0; i < maxclients->intvalue; i++)
	{
		client = &svs.clients[i];

		// clear history if they can't be hit (unlinked)
		if (!client->edict->area.prev)
		{
			client->antilag_history[client->antilag_head].time = 0;
			continue;
		}

		// don't go back past this time if they teleported/respawned
		if (client->edict->s.event == EV_PLAYER_TELEPORT || client->edict->s.event == EV_OTHER_TELEPORT || (client->edict->client->ps.pmove.pm_flags & PMF_TIME_TELEPORT))
			client->antilag_history[client->antilag_head].time = 0;
		
		client->antilag_head++;
		if (client->antilag_head >= NUM_ANTILAG_HISTORY)
			client->antilag_head = 0;

		head = client->antilag_head;

		// store all the collision-detection info and the time
		VectorCopy(client->edict->mins, client->antilag_history[head].mins);
		VectorCopy(client->edict->maxs, client->antilag_history[head].maxs);
		VectorCopy(client->edict->s.origin, client->antilag_history[head].origin);
		client->antilag_history[head].time = sv.time;
	}
}

static void TimeShiftLerp(float frac, vec3_t start, vec3_t end, vec3_t result)
{
	result[0] = start[0] + frac * (end[0] - start[0]);
	result[1] = start[1] + frac * (end[1] - start[1]);
	result[2] = start[2] + frac * (end[2] - start[2]);
}

static void TimeShiftClient(client_t *client, int time)
{
	int j, k;

	// find two entries in the history whose times sandwich "time"
	// assumes no two adjacent records have the same timestamp
	j = k = client->antilag_head;
	do {
		if (client->antilag_history[j].time <= time)
			break;

		k = j;
		j--;
		if (j < 0)
			j = NUM_ANTILAG_HISTORY - 1;
	}
	while (j != client->antilag_head);

	// save the current origin and bounding box
	VectorCopy(client->edict->mins, client->antilag_saved.mins);
	VectorCopy(client->edict->maxs, client->antilag_saved.maxs);
	VectorCopy(client->edict->s.origin, client->antilag_saved.origin);
	client->antilag_saved.time = sv.time;

	// if they didn't exist at the time then remove them from world so they don't get hit
	if (!client->antilag_history[j].time)
	{
		SV_UnlinkEdict(client->edict);
		return;
	}

	// if we got past the first iteration and haven't wrapped back to the head, we've
	// sandwiched, so we shift the client's position back to where he was at "time"
	if (j != k && j != client->antilag_head)
	{
		float	frac = (float)(time - client->antilag_history[j].time) /
			(client->antilag_history[k].time - client->antilag_history[j].time);

		// interpolate between the two origins to give position at time index "time"
		TimeShiftLerp(frac, client->antilag_history[j].origin, client->antilag_history[k].origin, client->edict->s.origin);

		// lerp these too, just for fun (and ducking)
		TimeShiftLerp(frac, client->antilag_history[j].mins, client->antilag_history[k].mins, client->edict->mins);
		TimeShiftLerp(frac, client->antilag_history[j].maxs, client->antilag_history[k].maxs, client->edict->maxs);
	}
	else
	{
		// otherwise use the closest that we have (may be latest or earliest)
		VectorCopy(client->antilag_history[k].origin, client->edict->s.origin);
		VectorCopy(client->antilag_history[k].mins, client->edict->mins);
		VectorCopy(client->antilag_history[k].maxs, client->edict->maxs);
	}

	// don't go through solid obstacles
/*	if (!VectorCompare(client->antilag_saved.origin, client->edict->s.origin))
	{
		trace_t tr = SV_Trace(client->antilag_saved.origin, client->edict->mins, client->edict->maxs, client->edict->s.origin, NULL, MASK_SOLID);
Com_DPrintf("tr %f\n", tr.fraction);
		VectorCopy(tr.endpos, client->edict->s.origin);
	}*/

	SV_LinkEdict(client->edict);
}

void AntiLag_Start(edict_t *ent, qboolean useping)
{
	int i, limit, time;
	client_t *client;

	client = &svs.clients[ent->s.number - 1];
	if (!client->antilag_time) // a bot?
		return;

	// get time of client's shot (within limit)
	if (useping)
		time = svs.realtime - (client->ping + 1000 / client->settings[CLSET_FPS]);
	else
		time = client->antilag_time;
	limit = sv_antilag->intvalue > 1 ? sv_antilag->intvalue : 500;
	if (time < svs.realtime - limit)
		time = svs.realtime - limit;

	// move everyone else (hittable) to where they were at that time
	for (i = 0; i < maxclients->intvalue; i++)
	{
		client = &svs.clients[i];
		if (client->edict != ent && client->edict->area.prev)
			TimeShiftClient(client, time);
	}
}

void AntiLag_Finish(trace_t *tr)
{
	int i;
	client_t *client;

	VectorClear(sv.antilag_lastdelta);

	for (i = 0; i < maxclients->intvalue; i++)
	{
		client = &svs.clients[i];
		if (client->antilag_saved.time != sv.time)
			continue;

		// if a client was hit, save the delta-position for blood
		if (tr && tr->ent == client->edict)
			VectorSubtract(client->antilag_saved.origin, client->edict->s.origin, sv.antilag_lastdelta);

		// move them back
		VectorCopy(client->antilag_saved.mins, client->edict->mins);
		VectorCopy(client->antilag_saved.maxs, client->edict->maxs);
		VectorCopy(client->antilag_saved.origin, client->edict->s.origin);
		SV_LinkEdict(client->edict);

		client->antilag_saved.time = 0;
	}
}
