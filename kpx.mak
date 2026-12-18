OUT = build-kpx
OBJ = $(OUT)\obj

CFLAGS = /nologo /O2 /Oi /GS- /MD /W3 /arch:SSE2 /fp:precise /D KINGPIN /D DEDICATED_ONLY /D WIN32 /D NDEBUG \
	/D _CRT_SECURE_NO_WARNINGS /D _CRT_NONSTDC_NO_DEPRECATE /Izlib /wd4244 /wd4305 /wd4018 /wd4996
CPPFLAGS = $(CFLAGS) /EHsc /D __STDC_LIMIT_MACROS
LFLAGS = /nologo /SUBSYSTEM:WINDOWS /OPT:REF /OPT:ICF /MACHINE:X86 /SAFESEH:NO /LARGEADDRESSAWARE
LIBS = ..\zlib\zlib.lib ws2_32.lib winmm.lib kernel32.lib user32.lib advapi32.lib legacy_stdio_definitions.lib

OBJS = \
	$(OBJ)\q_shared.obj \
	$(OBJ)\data-pool.obj $(OBJ)\maxminddb.obj \
	$(OBJ)\cmd.obj $(OBJ)\cl_votecore.obj $(OBJ)\cmodel.obj $(OBJ)\common.obj $(OBJ)\cvar.obj $(OBJ)\files.obj \
	$(OBJ)\md4.obj $(OBJ)\mersennetwister.obj $(OBJ)\net_chan.obj $(OBJ)\pmove.obj $(OBJ)\redblack.obj \
	$(OBJ)\sv_antilag.obj $(OBJ)\sv_ccmds.obj $(OBJ)\sv_dlpolicy.obj $(OBJ)\sv_ents.obj $(OBJ)\sv_game.obj \
	$(OBJ)\sv_init.obj $(OBJ)\sv_main.obj $(OBJ)\sv_plugin.obj $(OBJ)\sv_send.obj $(OBJ)\sv_user.obj $(OBJ)\sv_vote.obj $(OBJ)\sv_world.obj \
	$(OBJ)\conproc.obj $(OBJ)\net_wins.obj $(OBJ)\q_shwin.obj $(OBJ)\sys_win.obj

LINK_OBJS = \
	obj\q_shared.obj \
	obj\data-pool.obj obj\maxminddb.obj \
	obj\cmd.obj obj\cl_votecore.obj obj\cmodel.obj obj\common.obj obj\cvar.obj obj\files.obj \
	obj\md4.obj obj\mersennetwister.obj obj\net_chan.obj obj\pmove.obj obj\redblack.obj \
	obj\sv_antilag.obj obj\sv_ccmds.obj obj\sv_dlpolicy.obj obj\sv_ents.obj obj\sv_game.obj \
	obj\sv_init.obj obj\sv_main.obj obj\sv_plugin.obj obj\sv_send.obj obj\sv_user.obj obj\sv_vote.obj obj\sv_world.obj \
	obj\conproc.obj obj\net_wins.obj obj\q_shwin.obj obj\sys_win.obj

all: dirs $(OUT)\kpded2.exe plugins

plugins: dirs $(OUT)\ragdoll\sv_plugin.dll

$(OUT)\ragdoll\sv_plugin.dll: plugins\ragdoll_srv\sv_plugin.c game\kp_plugin_api.h game\game.h game\q_shared.h
	@if not exist $(OUT)\ragdoll mkdir $(OUT)\ragdoll
	@if not exist $(OUT)\plugobj mkdir $(OUT)\plugobj
	cl /nologo /O2 /Oi /GS- /MT /W3 /arch:SSE2 /fp:precise /D KINGPIN /D WIN32 /D NDEBUG /D _CRT_SECURE_NO_WARNINGS /D _CRT_NONSTDC_NO_DEPRECATE /Izlib /wd4244 /wd4305 /wd4018 /wd4996 /I. /LD /Fo$(OUT)\plugobj\ /Fe$@ plugins\ragdoll_srv\sv_plugin.c /link /MACHINE:X86 /SAFESEH:NO

qbsptest: dirs $(OUT)\kpx_qbsp_test.exe

nettest: dirs $(OUT)\kpx_net_test.exe

plugintest: dirs plugins $(OUT)\kpx_plugin_test.exe

votetest: dirs $(OUT)\kpx_vote_test.exe

dltest: dirs $(OUT)\kpx_dl_test.exe

$(OUT)\kpx_plugin_test.exe: kpx_plugin_test.c server\sv_plugin.c server\sv_plugin.h qcommon\files.c qcommon\cl_votecore.c qcommon\redblack.c game\q_shared.c game\kp_plugin_api.h
	@if not exist $(OUT)\testobj mkdir $(OUT)\testobj
	cl /nologo /O2 /Oi /GS- /MT /W3 /arch:SSE2 /fp:precise /D KINGPIN /D DEDICATED_ONLY /D WIN32 /D NDEBUG /D _CRT_SECURE_NO_WARNINGS /D _CRT_NONSTDC_NO_DEPRECATE /Izlib /D TEST_PLUGIN_A /wd4244 /wd4305 /wd4018 /wd4996 /I. /LD /Fo$(OUT)\testobj\ /Fe$(OUT)\test_plug_a.dll kpx_plugin_test.c /link /MACHINE:X86 /SAFESEH:NO
	cl /nologo /O2 /Oi /GS- /MT /W3 /arch:SSE2 /fp:precise /D KINGPIN /D DEDICATED_ONLY /D WIN32 /D NDEBUG /D _CRT_SECURE_NO_WARNINGS /D _CRT_NONSTDC_NO_DEPRECATE /Izlib /D TEST_PLUGIN_B /wd4244 /wd4305 /wd4018 /wd4996 /I. /LD /Fo$(OUT)\testobj\ /Fe$(OUT)\test_plug_b.dll kpx_plugin_test.c /link /MACHINE:X86 /SAFESEH:NO
	cl /nologo /O2 /Oi /GS- /MT /W3 /arch:SSE2 /fp:precise /D KINGPIN /D DEDICATED_ONLY /D WIN32 /D NDEBUG /D _CRT_SECURE_NO_WARNINGS /D _CRT_NONSTDC_NO_DEPRECATE /Izlib /wd4244 /wd4305 /wd4018 /wd4996 /I. /Fo$(OUT)\testobj\ /Fe$@ kpx_plugin_test.c server\sv_plugin.c qcommon\files.c qcommon\cl_votecore.c qcommon\redblack.c game\q_shared.c

$(OUT)\kpx_qbsp_test.exe: kpx_qbsp_test.c qcommon\cmodel.c game\q_shared.c qcommon\md4.c qcommon\qcommon.h qcommon\qfiles.h
	@if not exist $(OUT)\testobj mkdir $(OUT)\testobj
	cl /nologo /O2 /Oi /GS- /MT /W3 /arch:SSE2 /fp:precise /D KINGPIN /D DEDICATED_ONLY /D WIN32 /D NDEBUG /D _CRT_SECURE_NO_WARNINGS /D _CRT_NONSTDC_NO_DEPRECATE /Izlib /wd4244 /wd4305 /wd4018 /wd4996 /I. /Fo$(OUT)\testobj\ /Fe$@ kpx_qbsp_test.c qcommon\cmodel.c game\q_shared.c qcommon\md4.c

$(OUT)\kpx_net_test.exe: kpx_net_test.c qcommon\common.c qcommon\net_chan.c qcommon\pmove.c game\q_shared.c qcommon\kpx_proto.h game\game.h
	@if not exist $(OUT)\testobj mkdir $(OUT)\testobj
	cl /nologo /O2 /Oi /GS- /MT /W3 /arch:SSE2 /fp:precise /D KINGPIN /D DEDICATED_ONLY /D WIN32 /D NDEBUG /D _CRT_SECURE_NO_WARNINGS /D _CRT_NONSTDC_NO_DEPRECATE /Izlib /wd4244 /wd4305 /wd4018 /wd4996 /I. /Fo$(OUT)\testobj\ /Fe$@ kpx_net_test.c qcommon\common.c qcommon\net_chan.c qcommon\pmove.c game\q_shared.c winmm.lib

$(OUT)\kpx_vote_test.exe: server\sv_vote_test.c server\sv_vote.c qcommon\cl_votecore.c game\q_shared.c server\sv_vote.h qcommon\cl_votecore.h qcommon\kp_vote_baseline.h
	@if not exist $(OUT)\testobj mkdir $(OUT)\testobj
	cl /nologo /O2 /Oi /GS- /MT /W3 /arch:SSE2 /fp:precise /D KINGPIN /D DEDICATED_ONLY /D WIN32 /D NDEBUG /D _CRT_SECURE_NO_WARNINGS /D _CRT_NONSTDC_NO_DEPRECATE /Izlib /wd4244 /wd4305 /wd4018 /wd4996 /I. /Fo$(OUT)\testobj\ /Fe$@ server\sv_vote_test.c server\sv_vote.c qcommon\cl_votecore.c game\q_shared.c

$(OUT)\kpx_dl_test.exe: kpx_dl_test.c server\sv_dlpolicy.c server\sv_dlpolicy.h
	@if not exist $(OUT)\dltestobj mkdir $(OUT)\dltestobj
	cl /nologo /O2 /Oi /GS- /MD /W3 /arch:SSE2 /fp:precise /D KINGPIN /D DEDICATED_ONLY /D WIN32 /D NDEBUG /D _CRT_SECURE_NO_WARNINGS /D _CRT_NONSTDC_NO_DEPRECATE /Izlib /wd4244 /wd4305 /wd4018 /wd4996 /I. /Fo$(OUT)\dltestobj\ /c kpx_dl_test.c server\sv_dlpolicy.c
	cd $(OUT) && link /nologo /SUBSYSTEM:CONSOLE /MACHINE:X86 /SAFESEH:NO /out:kpx_dl_test.exe dltestobj\kpx_dl_test.obj dltestobj\sv_dlpolicy.obj ..\zlib\zlib.lib kernel32.lib legacy_stdio_definitions.lib

dirs:
	@if not exist $(OBJ) mkdir $(OBJ)

$(OUT)\kpded2.exe: $(OBJS) $(OUT)\kpded2.res
	cd $(OUT) && link $(LFLAGS) /out:kpded2.exe $(LINK_OBJS) kpded2.res $(LIBS)

$(OUT)\kpded2.res: win32\kpded2.rc
	rc /nologo /D KINGPIN /fo $@ win32\kpded2.rc

$(OBJ)\q_shared.obj: game\q_shared.c
	cl $(CFLAGS) /Fo$@ /c game\q_shared.c

$(OBJ)\data-pool.obj: geoip\data-pool.c
	cl $(CPPFLAGS) /TP /Fo$@ /c geoip\data-pool.c

$(OBJ)\maxminddb.obj: geoip\maxminddb.c
	cl $(CPPFLAGS) /TP /Fo$@ /c geoip\maxminddb.c

HDRS = \
	game\q_shared.h game\game.h game\kp_plugin_api.h \
	qcommon\qcommon.h qcommon\qfiles.h qcommon\kpx_proto.h qcommon\cl_votecore.h \
	server\server.h server\sv_dlpolicy.h server\sv_plugin.h server\sv_vote.h

$(OBJS): $(HDRS)

{qcommon}.c{$(OBJ)}.obj::
	cl $(CFLAGS) /Fo$(OBJ)\ /c $<

{server}.c{$(OBJ)}.obj::
	cl $(CFLAGS) /Fo$(OBJ)\ /c $<

{win32}.c{$(OBJ)}.obj::
	cl $(CFLAGS) /Fo$(OBJ)\ /c $<

clean:
	@if exist $(OUT) rmdir /s /q $(OUT)
