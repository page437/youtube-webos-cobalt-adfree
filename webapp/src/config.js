const CONFIG_KEY = 'ytaf-configuration-cobalt-adfree-v2';
const defaultConfig = {
  enableAdBlock: true,
  startupPage: 'home',
  enableSponsoredQrCodeBlock: true,
  enableSponsorBlock: true,
  enableSponsorBlockSponsor: true,
  enableSponsorBlockIntro: true,
  enableSponsorBlockOutro: true,
  enableSponsorBlockInteraction: true,
  enableSponsorBlockSelfPromo: true,
  enableSponsorBlockMusicOfftopic: true,
  enableSponsorBlockPreview: false,
  enableSponsorBlockFiller: false,
  enableSponsorBlockHook: false,
  enableAutoLogin: true,
  enableReturnYouTubeDislike: true,
  enableShorts: true,
  enableAutoSubtitles: false,
  qualityPreference: 'auto',
  nonDolbyGainPercent: 70,
  // This build routes the native gestures to the RED key: one press turns the
  // screen off, holding it starts the visualizer.
  blueVisualizerGesture: 3,
  blueScreenOffGesture: 1,
  // Assignable keys (BLUE, YELLOW, 0-9); see remote-keys.mjs.
  remoteKeyBindings: {
    blue: 'freezeFrame',
    yellow: 'none',
    digit0: 'subtitles',
    digit1: 'speedDown',
    digit2: 'none',
    digit3: 'speedUp',
    digit4: 'none',
    digit5: 'none',
    digit6: 'none',
    digit7: 'none',
    digit8: 'none',
    digit9: 'none'
  },
  disableAv1: false,
  oledBlackTheme: false,
  hideEndscreenCards: false,
  hideStillWatching: true,
  enableDeArrow: false,
  enableDeArrowTitles: true,
  enableDeArrowThumbnails: true,
  hideYouTubeLogo: false,
  onScreenClockMode: 'off',
  onScreenClockPosition: 'top-right',
  onScreenClockFormat: '24h'
};

let localConfig = window.__ytafConfigState;

if (!localConfig || typeof localConfig !== 'object') {
  try {
    localConfig = JSON.parse(
      window.localStorage[CONFIG_KEY] || JSON.stringify(defaultConfig)
    );
  } catch (err) {
    console.warn('Config read failed:', err);
    localConfig = { ...defaultConfig };
  }

  window.__ytafConfigState = localConfig;
}

export function configRead(key) {
  if (localConfig[key] === undefined) {
    console.warn(
      'Populating key',
      key,
      'with default value',
      defaultConfig[key]
    );
    localConfig[key] = defaultConfig[key];
  }

  return localConfig[key];
}

function dispatchConfigChanged(target, key, value) {
  try {
    target.dispatchEvent(
      new CustomEvent('ytaf-config-changed', {
        detail: { key, value }
      })
    );
  } catch (err) {
    const event = document.createEvent('Event');
    event.initEvent('ytaf-config-changed', true, true);
    event.detail = { key, value };
    target.dispatchEvent(event);
  }
}

export function configWrite(key, value) {
  console.info('Setting key', key, 'to', value);
  localConfig[key] = value;
  window.__ytafConfigState = localConfig;
  window.localStorage[CONFIG_KEY] = JSON.stringify(localConfig);

  let applyResult = null;

  if (key === 'enableShorts') {
    if (typeof window.__ytafApplyShortsState === 'function') {
      try {
        applyResult = window.__ytafApplyShortsState();
      } catch (err) {
        console.error('[ytaf shorts] live apply threw', err);
      }
    }
  }

  dispatchConfigChanged(document, key, value);
  dispatchConfigChanged(window, key, value);

  return applyResult;
}
