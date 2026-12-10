self.onmessage = ({data}) => {
  self.postMessage({
    id: data.id,
    result: {
      abiVersion: 3,
      hasFfmpeg: true,
      buildInfo: 'telosnex_ffmpeg ABI mismatch test Worker',
    },
  });
};
