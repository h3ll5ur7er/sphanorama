/**
 * The worker's half of `IExportAccess`: what the page has said about sharing, and the way for a file to
 * reach it.
 */

/** A file the core wrote, on its way to a person. `share` is what the core chose, and otherwise it is saved. */
export interface ExportedFile {
  name: string;
  type: string;
  share: boolean;
  bytes: Uint8Array<ArrayBuffer>;
}

export interface ExportHost {
  canShare(): boolean;
  setCanShare(can: boolean): void;
  takeFile(file: ExportedFile): void;
}

export function createExportHost(send: (file: ExportedFile) => void): ExportHost {
  // Until the page says otherwise a file is saved, which every browser can.
  let can = false;
  return {
    canShare: () => can,
    setCanShare(said: boolean) {
      can = said;
    },
    takeFile: send,
  };
}
