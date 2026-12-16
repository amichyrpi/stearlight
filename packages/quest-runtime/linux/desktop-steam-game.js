// Gaming Mode owns the game's launch and its Steam Cloud session.
globalThis.__stearlightDesktopPlay ??= async (gameId, ...args) => {
  const appid = String(gameId);
  if (/^[1-9][0-9]{0,9}$/.test(appid)) {
    try {
      const response = await fetch('http://127.0.0.1:27771/', {
        method: 'POST',
        headers: {
          'Authorization': 'Bearer ' + __STEARLIGHT_DESKTOP_TOKEN__,
          'Content-Type': 'application/json',
        },
        body: JSON.stringify({ operation: 'launch-game', appid }),
      });
      if (response.ok && (await response.json()).value?.handled) return;
    } catch (error) {
      console.error('Stearlight could not hand the game to Gaming Mode', error);
    }
  }
  return SteamClient.Apps.RunGame(gameId, ...args);
};
