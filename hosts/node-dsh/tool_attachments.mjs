import {createHash} from 'node:crypto';
import {isDeepStrictEqual} from 'node:util';
import LocalAttachmentProvider from '@deepseek-ai/dsh-attachment-local';

export const toolAttachmentTransport = 'dunlin.tool-attachments@1';
const rawLimit = 512 * 1024;
const envelopeLimit = 1024 * 1024 - 4096;

// This tracks what a particular ToolRuntime invocation published. The
// underlying pinned provider remains responsible for immutable bytes.
export function installToolAttachmentProvider(ctx, config, execution) {
  function remember(type, ref) {
    const refs = execution.getStore()?.attachmentRefs;
    if (refs && refs.length < 64) refs.push({type, ref: structuredClone(ref)});
    return ref;
  }

  class ToolAttachmentProvider extends LocalAttachmentProvider {
    async saveFile(input) {
      return remember('file', await super.saveFile(input));
    }

    async saveFileStream(input) {
      return remember('file', await super.saveFileStream(input));
    }

    async saveImage(input) {
      return remember('image', await super.saveImage(input));
    }

    async saveImages(inputs) {
      return (await super.saveImages(inputs)).map(ref => remember('image', ref));
    }
  }
  return new ToolAttachmentProvider(ctx, config);
}

function refused(code) {
  return {isError: true, content: [{type: 'text', text: 'Attachment export refused'}],
    attachmentExportError: code};
}

export async function exportToolAttachments(provider, result, refs, signal, correctiveContexts) {
  if (result.isError && !(correctiveContexts && result.additionalContexts?.length)) return result;
  const blocks = [...result.content, ...(result.additionalContexts ?? []).flatMap(message => message.content)];
  const selected = new Set();
  let total = 0;
  for (const block of blocks) {
    const {type, attachment} = block ?? {};
    if (type !== 'image' && type !== 'file') continue;
    const entry = refs.find(candidate => candidate.type === type && isDeepStrictEqual(candidate.ref, attachment));
    if (!entry) return refused('unowned_reference');
    if (selected.has(entry)) continue;
    const {ref} = entry;
    if (!Number.isSafeInteger(ref.bytes) || ref.bytes < 0 || ref.bytes > rawLimit - total)
      return refused('attachment_limit');
    selected.add(entry);
    total += ref.bytes;
  }
  if (!selected.size) return result;

  const nativeAttachments = [];
  try {
    for (const {type, ref} of selected) {
      signal.throwIfAborted();
      let bytes;
      if (type === 'image') {
        const stored = await provider.readImage(ref, signal);
        bytes = Buffer.from(stored.data);
      } else {
        const parts = [];
        let length = 0;
        for await (const part of provider.readFileStream(ref, signal)) {
          length += part.byteLength;
          if (length > ref.bytes) return refused('attachment_unavailable');
          parts.push(Buffer.from(part));
        }
        bytes = Buffer.concat(parts, length);
      }
      if (bytes.length !== ref.bytes) return refused('attachment_unavailable');
      nativeAttachments.push({type, attachmentId: ref.attachmentId, name: ref.name, bytes: ref.bytes,
        sha256: createHash('sha256').update(bytes).digest('hex'), base64: bytes.toString('base64'),
        ...(type === 'image' ? {mediaType: ref.mediaType, width: ref.width, height: ref.height} : {})});
    }
    signal.throwIfAborted();
    const wire = {...result, nativeAttachments};
    return Buffer.byteLength(JSON.stringify(wire)) <= envelopeLimit ? wire : refused('attachment_limit');
  } catch {
    return refused('attachment_unavailable');
  }
}
