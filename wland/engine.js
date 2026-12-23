// wland engine: the compositor half of wland with no DOM.
//
// Loads the core wasm (core/src/wasm.zig is its ABI), owns the link to the
// relay (protocol/STREAM.md frames) and the buffer source (EngineOptions.
// buffers), and turns everything the compositor does into plain-data events;
// takes plain-data calls for input and output state. It touches no DOM and no
// window globals, so it runs on a page, in a Worker or in Node. The types
// below are the contract; the rules that matter:
//
// - Every event and every call argument is structured-cloneable. A Worker
//   adapter posts events across and turns calls into messages; nothing here
//   returns a value a caller depends on.
// - A commit event's `pixels` is a VIEW (into the link message, into wasm
//   memory, into the staging buffer or into the buffer source's own memory,
//   HandleSource.view), valid only while the event is being
//   dispatched. Consume it synchronously (paint, upload, or copy); a Worker
//   adapter copies it and may transfer the copy. No second copy is made on
//   the same-thread path. The same goes for a GPU commit's `image` (what
//   EngineOptions.gpu resolved, for a virtgpu or an external buffer): draw
//   it during dispatch; the ACK that lets the client reuse the buffer
//   follows the dispatch.
// - Events raised while the core is running (role changes, titles, grabs...)
//   are queued and dispatched as soon as the wasm call returns, so a handler
//   may call back into the engine without re-entering the core. Order is
//   preserved, and a commit is always dispatched after the events of the WIRE
//   frames that precede it.
// - Link messages are processed strictly in order, one at a time. A message
//   that arrives while another is being processed (a handler that makes the
//   link deliver synchronously, or a pending buffer-source promise) waits in
//   the inbox.
// - A link may open again after it closed (createStreamLink over a stream of
//   connections). Every open starts a fresh compositor; every close first
//   ends each app conn of the old link the way a relay CONN_CLOSE would (the
//   relay has dropped them), so consumers see a 'disconnect' per conn before
//   'close' and keep no state for apps that are gone.
// - dispose() ends it all for good: the link is closed, every buffer token
//   closed, and nothing is emitted or sent afterwards.
// - A link whose relay announces FEATURE session (STREAM.md "Profiles")
//   has its compositor in the relay: the engine swaps the remote core
//   (remote-core.ts) in for the wasm's — input becomes CALL frames, the
//   relay's EVENT/SURFACE frames become the same events — and is sent the
//   scene on every attach ('synced' when it is complete). Its close ends
//   the apps here as above, but not in the relay; the next link starts on
//   the local core again until its FEATUREs say otherwise.

import { parseKeymap,                 } from './keymap.js';
import { createRemoteCore, FRAME_CALL, FRAME_EVENT, FRAME_SURFACE, SURFACE_LEN,                                    } from './remote-core.js';

export { createWsLink } from './link-ws.js';
export { createStreamLink } from './link-stream.js';
export { EVDEV, parseKeymap,                                } from './keymap.js';
                                                                 

// --- the contract ---------------------------------------------------------
//
// The engine/view boundary is message-passable: every Event below and every
// argument of every Engine call is structured-cloneable plain data, and no
// call returns a value a caller depends on. Running the engine in a Worker is
// an adapter: post events to the page, post calls to the worker.
//
// Pixel lifetime: CommitEvent.pixels is a VIEW into the link message, into
// wasm memory, into the engine's staging buffer or into the buffer source's
// memory (HandleSource.view: possibly a SharedArrayBuffer; `slice()` still
// makes an ordinary copy). It is valid only while the
// event is being dispatched (inside onEvent). Consume it synchronously — paint
// it, upload it, or copy it. A Worker adapter copies it (`ev.pixels.slice()`)
// and may transfer the copy. Everything else in an event (including `damage`)
// is owned by the event. Read the pixels BEFORE calling back into the engine
// from the same dispatch: any engine call (input, focus, output...) may run
// the core and grow its memory, which detaches a `pixels` that views wasm
// memory (BUFFER_LZ commits, and buffer-source commits with `rgba`) — it then
// reads as empty. (createWland's view presents before it focuses a new
// window for that reason.)

/** Surface role: 0 none (unmapped), 1 toplevel, 2 subsurface, 3 cursor
 *  image, 4 popup, 5 dnd icon (the ROLE_* constants). */
                                         
/** Role values (SurfaceEvent.role, CommitEvent.role). */
export const ROLE_NONE = 0;
export const ROLE_TOPLEVEL = 1;
export const ROLE_SUBSURFACE = 2;
export const ROLE_CURSOR = 3;
export const ROLE_POPUP = 4;
export const ROLE_DND_ICON = 5;

/** Window edges, bits of a mask: ResizeEvent.edges, Engine.setTiled's
 *  `edges`, ConfigureEvent.tiled. */
export const EDGE_TOP = 1;
export const EDGE_BOTTOM = 2;
export const EDGE_LEFT = 4;
export const EDGE_RIGHT = 8;

/** The transport to the relay. `createWsLink` is the WebSocket one. */
                       
                                                            
                                        
                                                                              
                                                    
                                             
                                                                                  
                                  
                                                                           
                                                                           
                                                                        
                 
 

/** A Link that can always be ended (what createWsLink and createStreamLink
 *  return). */
                                                    

/** Open → messages → close, in that order. A link MAY open again after it
 *  closed (createStreamLink over several streams); each open starts a fresh
 *  compositor in the engine, and before each 'close' event the engine ends
 *  the old link's app conns ('disconnect' per conn), since the relay dropped
 *  them. onClose may also come without an onOpen (the connection failed). */
                                
                 
                                          
                                     
                                              
                                
 

                                
             
                                                                             
                                                                             
                                                                                  
                              
                                                                   
                                                                        
                                                                        
                 
                                                          
                                                                          
                                                                           
                                                                         
                                                                             
                                             
                         
                                                                        
                                                                       
                                                                            
                                                                          
                                                                
                                                                          
                                                                         
                                                                       
                           
                                              
                                                                    
                                                                         
                                                                           
                                                                            
                                                                
                  
                                                                          
                                                                           
                                                                             
                                                                            
                                                                          
                                                                      
                                                          
                 
                                                                        
                                                                
                                                                           
                                                             
                                                                 
                                                                    
                                                                   
                                                                           
                                                                     
                                                                          
                                                
                                                                            
                                                                            
                                                                 
                                    
                                                                           
                                                                         
                                                                        
                                                                           
                                                                          
                                                                            
                                                                           
                                                                       
                  
 

// --- buffer handles (STREAM.md v2: HANDLE_OPEN / HANDLE_CLOSE / COMMIT / ACK)

/** A buffer handle the relay announced (STREAM.md HANDLE_OPEN), decoded by
 *  the core. It names `size` bytes of shared memory, handle bytes
 *  0 … size−1. Sizes and offsets are exact integers (< 2^53). */
                          
                                                                            
                                                                          
                
                                               
                                                                            
                                                                            
                                                 
                                                                              

/**
 * The embedder's access to buffer memory the relay shares by handle (EngineOptions.buffers). The engine reads committed
 * pixels in place through it instead of receiving them in the stream.
 *
 * Calls: always from the engine's own thread, while it processes a link
 * message, one at a time, never re-entrantly.
 *
 * - open(): when HANDLE_OPEN arrives. Return a token (any value) that the
 *   other calls get back, or throw/reject: the handle is then broken, an
 *   'error' event reports it, and commits that use it are acknowledged
 *   without presenting.
 * - read(): while processing a COMMIT that names the handle. Copy
 *   `dst.length` bytes starting at handle byte `offset` into `dst`, the
 *   engine's staging memory. Always in range: offset + dst.length ≤ size.
 *   Per COMMIT: one call per damage rect's span (its first to its last
 *   byte, the rows between whole; spans that overlap or lie within 4 KiB
 *   merge) — or a single call over all of them once the source has answered
 *   any read with a promise (each read is then a round trip).
 *   Throw/reject if the memory is gone (only happens while the app's
 *   connection is ending): that commit is skipped and acknowledged.
 *   Not called for a COMMIT that readv() or view() (below) served.
 * - readv() (optional; used instead of read() when present): the same
 *   spans, all of one COMMIT in ONE call — `reads` in ascending offset
 *   order, disjoint, each as read() would get it — and one promise if any.
 *   For a source whose reads are round trips (memory in a worker): one
 *   round trip per commit that copies only the damaged spans, where read()
 *   would copy everything from the first damaged byte to the last. The
 *   `dst`s are views of one staging buffer, valid until the call (or its
 *   promise) settles. Same failure rule as read().
 * - view() (optional; tried first when present): synchronous, no copy by
 *   the source. Return views of the memory itself covering handle bytes
 *   [offset, offset + length) — one Uint8Array, or several (scattered page
 *   runs) that follow each other in order and add up to `length` — or
 *   null/undefined to decline (the engine then uses readv()/read() for this
 *   COMMIT). `length` is the committed buffer's extent (its first byte to
 *   its last pixel's), one call per COMMIT. The engine copies the damaged
 *   spans out of several views; ONE view it hands to the commit event as
 *   `pixels` with no copy at all (the WebGL presenter uploads straight from
 *   it). The views must stay readable until the commit's dispatch returns,
 *   which means the memory must not change owner or move because of an
 *   engine call made from that dispatch; the engine keeps none of them
 *   afterwards. They may view a SharedArrayBuffer (memory another thread
 *   owns): the relay doesn't release the wl_buffer before the ACK, which
 *   follows the dispatch, so a well-behaved client isn't writing. Throw if
 *   the memory is gone (same rule as read()); views that don't add up to
 *   `length` fail the COMMIT the same way.
 * - close(): on HANDLE_CLOSE, for every handle of a connection when the app
 *   disconnects, and for all handles when the link closes — exactly once per
 *   token open() returned, and never while a read()/readv() of that token is
 *   pending (a close that falls due meanwhile, e.g. the link closing, waits
 *   until the read's promise settles). Never throws, also when the memory is already gone
 *   (export released, process exited); fire-and-forget any async work. Must
 *   not disturb other tokens: the same memory may be open under two handles.
 *
 * Sync or async: open(), read() and readv() may return a Promise. While one
 * is pending the engine processes no further link frames (later frames and
 * messages queue, in order; input calls carry on, tick() ships motion but
 * fires no frame callbacks), so ordering is kept. A plain return value takes
 * the synchronous path: no promise is made and nothing is copied twice.
 * Prefer synchronous: each pending promise stalls presentation. With
 * unkernel:
 *   - kernel on the engine's thread (inline mode, or the engine running in
 *     the kernel's worker): open = check the export exists (a guest export's
 *     page list is at the host before its id can arrive); view =
 *     `file.views(offset, length)` (kwshm's views are scattered page runs,
 *     valid only until the kernel runs again — the engine is done with them
 *     before that), or read = copy those runs into `dst`. A token must stay
 *     bound to its export: once the guest releases it, view()/read() fail
 *     rather than resolving the id again.
 *   - kernel in a worker, engine on the page: the host only gets copies,
 *     asynchronously (`ShmFile.read()` resolves when the kernel next yields):
 *     open = `vm.shm.openId(id)`, readv = `Promise.all(reads.map(async (r)
 *     => r.dst.set(await file.read(r.offset, r.dst.length))))` — the calls
 *     are posted together, so the commit waits for one kernel yield, not
 *     one per span. (A worker whose kernel memory were a SharedArrayBuffer
 *     shared with the page could offer view() instead: no round trip.)
 * No change notification and no refresh: the engine reads at commit time, and
 * a handle's size never changes (the relay opens a new handle instead).
 */
                                        
                                                           
                                                                        
                                                        
                                                                       
                                                                             
                                                                                                         
                        
 

/** One span of a HandleSource.readv(): copy `dst.length` bytes from handle
 *  byte `offset` into `dst`. */
                             
                 
                  
 

// --- GPU and external buffers (STREAM.md COMMIT kinds virtgpu, external) ---

/** A GPU buffer the relay named instead of shipping its pixels (STREAM.md
 *  COMMIT, buffer kind virtgpu), decoded by the core: a resource the
 *  embedder's renderer holds that a client rendered into. */
                         
                  
                                                                          
                                                                         
                                                                            
                   
                                                                    
                
                 
                                                                      
                                                                     
                                                             
                 
                                                                         
                                      
                
                                                                             
                 
                 
                                                                         
                                                   
                   
 

/** An external buffer the relay named (STREAM.md COMMIT, buffer kind
 *  external), decoded by the core: content only the embedder knows, named
 *  by an opaque id a client gave wland_external_buffer_manager_v1
 *  (protocol/wland-external-buffer-v1.xml). Every field is the client's
 *  claim, held to the protocol's rules (the core checked them); whether the
 *  id names anything, of this size and format, is the resolver's to check. */
                              
                                                        
                                                                            
                                                                            
                                                                          
                                                                            
                                                      
             
                                                                      
                  
                
                 
                                                                         
                                                                             
                                                      
                 
                                                                       
                
 

/**
 * The embedder's access to the buffers a relay names instead of shipping
 * their pixels (EngineOptions.gpu): GPU resources (resolve, a GpuRef) and
 * external buffers (resolveExternal, an ExternalRef). It turns a ref into
 * something its consumers draw — for createWland's view a
 * CanvasImageSource (an ImageBitmap, OffscreenCanvas, canvas or VideoFrame:
 * WebGL textures can't be shared across contexts, images can), for
 * wland/headless an RgbaImage.
 *
 * Both resolvers are optional, and which ones are present is what the
 * compositor offers apps (set before each link's FEATURE frames): resolve —
 * linux-dmabuf in front of a virtgpu relay; resolveExternal —
 * wland_external_buffer_manager_v1 in front of a relay with external
 * buffers. A source with neither is as none. A commit whose resolver is
 * missing is still dispatched, with `image` null (EngineOptions.gpu); the
 * other resolver is never asked in its place.
 *
 * - resolve() / resolveExternal(): while the engine processes the COMMIT
 *   naming the buffer, from its own thread, one at a time. Return the
 *   buffer's CURRENT content (what the client rendered before this commit),
 *   or null to show nothing new (the surface keeps its last content, and
 *   the surface's next commit — `damage` here and on the event — is the
 *   whole buffer: the relay can't know this one was missed). Throwing
 *   counts as null and is logged. May return a Promise: the engine then
 *   processes no further link frames until it settles (as with
 *   HandleSource), so order holds; prefer synchronous.
 * - The result rides the commit event (`image`). Consumers draw it during
 *   that event's dispatch and never keep it; after the dispatch the engine
 *   calls release(image) (if given) and then ACKs the commit, which lets the
 *   relay hand the buffer back to the client — so the page must not read
 *   the buffer's content for this commit after the result has been drawn.
 *   Copy-on-commit: nothing samples it later.
 * - Orientation: the image's row 0 is the buffer's top row (flip a GL
 *   framebuffer's bottom-up rows, and honour `flags & 1`, y_invert, here).
 *   Size: width × height of the ref (a different size is scaled to it).
 *   Alpha: drawn as the browser treats the image (an ImageBitmap's alpha is
 *   straight to a 2D canvas); X formats must come out opaque.
 * - External buffers: the relay knows no device and waits for nothing —
 *   the client has its content complete at the embedder before it commits,
 *   or the resolver waits (a promise, which stalls the whole link). An id
 *   the embedder no longer has resolves to null.
 */
                                         
                                                            
                                                                                                                     
                                                                          
                                                                           
                                    
                                                                                                                                  
                                                                          
                                                                       
                                                                           
                                                                            
                                                    
                           
 

                              
                  
                   
                                                         
                  
                                      
                  
                                                     
                      
                                                                         
                        
 

                         
                                        
                           
                                                                                
                                        

                                                                     
                
                                                                         
                                                                           
                                                                          
                                                                       
                                     
                  

                                                                             
                                                                        
                                              
                                                  
                                                                                  
                                                 
                                               
                                         
                                                               
                                                                          
                                                                         
                                                                    
                                                                           
                                                                      
                                                                          
                                                                         
                                                                           
                                                                        
                          
                                                                                                    
                                                                        
                                                                       
                                                                         
                                                                    
                                                                        
                                                                          
                                                                       
    
                                                                      
                                                                          
                                                                       
                                                                          
                                                        
                                                                        
                                                                          
                                                                         
              
                                             

                                                                    
                                                
                                                                          
                                                                        
                                                                          
                                                                            
                                                                        
              
                                                                                                   
                                                                          
                                   
                                                                                      
                                                                                    
                                                                              
                                      
                                                                                              
                                                                           
                                                                            
                                                                           
                                                                      
                                                                          
                                                            
                                                                     
                                                                          
                                                  
                                                                                                 
                                                                                  
                                                        
                                 
                                                                           
                                                                               
                                  
                                                                    
                                                        
                                    
                                                     
                                    
                                                                        
                                          
                                                                        
                                                                  
                                                                       
                                                                            
                                                                            
                                                                          
                                                                      
                                         
                                                           
                                                                        
                                                                          
                                                                           
                                                                      
                                                                           
                                                                         
                                                  
                                         
                                                                         
                                                                         
                                                    
                       
                                                                        
                                                                         
                                                                      
                                                          
                                                                       
                                                                            
                                                                          
                                          
                                      
                                                                     
                                                     
                                                    

                              
                                                                  
                                                    
                                                                         
                                                          
    
                                                                        
                                                                          
                                                                         
                                                            
                                                                           
                                                                                      
                                                                         
                                                                            
                                                      
                                                                          
                                                                            
                                                                       
                                                                           
                                                                            
                                                                            
                                                                      
                                                                          
                                                                           
                                                                          
                                                                           
                                                                           
                                                                            
                                                                         
                                                                            
                                                                          
                                                                          
                                 
                                                                                                  
                                                                           
                                                                       
                                                     
                                                                        
                                                                    
                                                                        
                                                                         
                                                                            
                                                                     
                                                                          
                                                                        
                                                                     
                                                                        
                                                                           
                                                                          
                                                                           
                                                                         
                                 
                                                                    
                                                                         
                                                                           
                                                                            
                                                                     
                                                                         
                                                                     
                                                                       
                                                                 
                                                                          
                                                                            
                                                                            
                                                                            
                                                                           
                                                          
                                                                               
                                                                    
                                                                           
                                                                      
                                                         
                                             
                                                                         
                                                         
                                                                                      
                                                                           
                                                                            
                                                                        
                                                                           
                
                                  
                     
                                                                         
                                                                          
                                                                           
                                                                       
                                                                          
                                                                          
                                                                       
                                                                         
                                                                        
                                                                        
                                                                           
                                                                        
               
                                                                 
                                                                         
                                                                         
                                                                        
                               
                                                                       
                                                                      
                                                                         
                       
                                                                      
                                                                      
                                                                     
                                                                           
            
                       

                                                                  
                                                                        
                                                                             
                                                 
                                                                      
                                                                          
                                                                         
                                                      
                                                                    
                                                                   
                                                                     
                                     
                                     
                                                                         
                                                                            
                                                                           
                                                                            
                                                                       
                                                                   
                                                                      
                                                                          
                    
                                    
                                                                 
                                                                     
                                                                           
                                                                            
                                                                       
                                                                       
                                                              
                                                                             
                                                                          
                                                                           
                                                                          
                 
                                                                          
                                                                      
                                                                           
                                                                     
                                                                       
                                                                          
                                                                          
                                                                           
                                                          
                                                                                                             

                                                                    
                                                                      
                                                                          
                                                                          
                                                                        
                                                                         
                                                                       
                                                                      
                                                                          
                                                                           
                                   
 

// --- events ---------------------------------------------------------------

                   
                                                  
                                                               
                                                                                                                                    
                   
                                                                                                                               
                               
                                                 

/** The link is up and the compositor initialised; input calls work now. */
                                           
/** Session links only (Engine.session()): the scene the relay sends a
 *  link that attaches — every app conn, surface, window state, buffer,
 *  cursor and the selection, as events like any others — is all there. */
                                               
                                                             
/** The link closed. takenOver: another tab claimed the session. Every app
 *  conn of the link got its 'disconnect' first. A stream link over an
 *  iterable source may 'open' again (a fresh compositor, no apps yet). */
                                                                 
/** Wire-level debug line (every decoded message). */
                                                       

/** A surface's role was assigned or changed (None = unmapped). */
                               
                  
               
                  
             
                                                                      
               
                                
                  
                           
             
 

/** Pixel formats a commit can carry ('gpu': none — the content is
 *  CommitEvent.image, the buffer CommitEvent.gpu or CommitEvent.external):
 *  - 'rgba': canvas-ready RGBA, packed per damage rect: BUFFER frames (copy
 *    backend), or buffer-source commits with EngineOptions.rgba (swizzled by
 *    the core's `wland_swizzle`). Alpha already forced opaque for xrgb.
 *  - 'bgra' (wl_shm ARGB8888) / 'bgrx' (XRGB8888): wl_shm memory as the
 *    client wrote it, read through the buffer source: bytes B, G, R, A|X per
 *    pixel, rows `stride` bytes apart. 'bgra' alpha is premultiplied; 'bgrx'
 *    X is undefined — present it as 255. Presenters keep the copy path's
 *    alpha policy: bgrx → opaque, bgra alpha passed through unchanged (the
 *    view's GL presenter swaps channels and forces alpha in its shader; its
 *    2D presenter swizzles in JS — normally it gets 'rgba' instead, see
 *    EngineOptions.rgba). */
                                                           

/** A rectangle in a surface's local logical px. */
                                                                                       

/** A wl_surface.commit that latched new pixels. */
                              
                 
               
                  
             
               
                                                                         
                                                                         
                                                                           
                                                                      
                                                                            
                  
                                                                           
                                                                       
                                                                            
                                                                         
                                                                           
                                                                           
                                                  
             
                                                                           
                                                                        
                                                                         
                                                              
            
            
                                                                 
                                                                       
                                                                           
                                                                      
                     
                      
                     
                                                                            
                                                                
                                                                          
                                                                       
                                                                           
                                                                          
                           
                                
                
                 
                                                                             
                                                                       
                       
                        
                      
                                                                           
                                 
                 
                                                                       
                                                                         
                                                                          
                                                                       
                                                                           
                                                                               
                     
                                                                          
                                                             
                                                                       
                                                     
                                                                            
                                                                             
                                                                            
                                                   
                                                
                     
                                                                  
                                                                         
                                 
               
                                                                       
                                                
                         
                                                                      
                                                                           
                                                                         
                                                                          
                       
                  
 

                                                                                
/** A subsurface or popup moved or was restacked without a commit of its
 *  own: its parent chain changed (a popup's parent window geometry — a CSD
 *  window maximizing —, a parent popup's reposition, a parent subsurface's
 *  set_position), or its parent's commit applied a place_above /
 *  place_below. `x`/`y`/`z` as CommitEvent's: from the root's origin, the
 *  place among its siblings (absent: unchanged). */
                                                                                                                    
/** The app hung up; drop everything for this conn. */
                                                                     
/** The clipboard selection changed: an app set or cleared it, its source or
 *  conn went, the embedder set its own (setSelection), or the link closed.
 *  `conn`: the app that owns it (0 = the embedder's own, or none);
 *  `mimes`: the types it offers ([] = the clipboard is empty). An app's
 *  `conn` with no `mimes` is that app clearing it (set_selection(null));
 *  `conn` 0 with none: its owner went (source destroyed, app gone, link
 *  closed) or the embedder cleared its own. Read the data with
 *  readSelection. Not the primary selection. */
                                                                                    
                                                                                           
/** xdg_toplevel.set_app_id: the app the toplevel belongs to (by convention
 *  its .desktop file's basename, e.g. 'org.gnome.Nautilus'; foot says
 *  'foot'). Like the title it may come before the window's first commit,
 *  and change later. */
                                                                                            
/** A commit changed the toplevel's size hints (xdg_toplevel.set_min_size /
 *  set_max_size, double-buffered): window geometry px (the box
 *  CommitEvent.geometry and requestResize mean), 0 = no limit in that
 *  dimension. All 0 again when the xdg_toplevel goes. requestResize clamps
 *  to them already; an embedder's window manager can use them to not offer
 *  a size (a tile, a resize edge) the app will refuse. */
                                  
                      
               
                  
               
               
               
               
 
/** A toplevel's decoration mode changed (EngineOptions.decorations
 *  'server' only): `decorated` true = it was configured server_side and
 *  draws no frame of its own, the embedder is expected to draw one; false =
 *  client-side again (it asked for client_side, destroyed its decoration
 *  object, or its xdg_toplevel went). An app that makes its decoration
 *  object before its first commit (the usual order) is told at its initial
 *  configure, before its first buffer: before the window's first commit
 *  event. Toplevels never told are client-side. Sizes stay the app's
 *  content: the core adds no frame (Engine.setBounds is for that). */
                                                                                                          
/** The pointer image `conn` set while its surface holds the pointer; the
 *  last of these wins until the pointer leaves the client's surfaces.
 *  - wp_cursor_shape: `cursor` is a CSS cursor name, `surface` 0.
 *  - wl_pointer.set_cursor with a surface: `surface` is the cursor surface
 *    (role 3); the image is its committed buffer (its commit events, also
 *    every later one: animated cursors), the hotspot `hotspotX/Y` in its
 *    surface-local logical px. `cursor` is 'default', what to show if you
 *    don't draw the image. Re-sent when the hotspot moves; a cursor surface
 *    without a buffer (yet, or any more) or destroyed reads as hidden.
 *  - set_cursor NULL: `cursor` 'none' (hidden), `surface` 0.
 *  - the pointer left: `cursor` '' (default), `surface` 0. */
                              
                 
               
                 
                  
                   
                   
 
/** zwp_text_input_v3 enabled/disabled; x/y/width/height is the surface-local
 *  text cursor rect (where an IME candidate window belongs). */
                                 
                     
               
                  
            
            
                
                 
 
/** A commit changed where a surface takes pointer input
 *  (wl_surface.set_input_region). The embedder picks, so it applies it: a
 *  point outside the region does not hit the surface and falls through to
 *  whatever is below. `region`: disjoint [x, y, w, h] rects in surface-local
 *  logical px (owned by the event; they may reach past the surface — clip
 *  to it; empty = no input at all), or null = the whole surface, which is
 *  also what a surface that never got this event has. See inRegion. */
                                                                                                                    
/** The pointer lock `conn` wants changed (zwp_pointer_constraints_v1
 *  lock_pointer; the core decides when it applies: the surface holds the
 *  pointer, which is inside the lock's region). `surface`: lock the
 *  browser's pointer to that surface (Element.requestPointerLock on its
 *  hit target — browsers grant it only during or shortly after a user
 *  gesture, so retry at the next press on the surface while it is still
 *  wanted) and report the grant with pointerLockGranted, a loss with
 *  pointerLockLost. 0: the lock is not wanted any more — exit the
 *  browser's pointer lock (no report needed). */
                                                                                         
/** The app got its first wl_touch (`bound` true: send it fingers with
 *  touchDown/touchMotion/touchUp/touchFrame) or released its last (false:
 *  send them as the pointer again). Engine.touchBound answers the same. Not
 *  sent when the app goes ('disconnect' is) or the link closes; a session's
 *  scene replay carries it for every app that has one. */
                                                                                      
/** The core sent a toplevel an xdg_toplevel configure (whoever caused
 *  it: your call, the app's own request, keyboard focus, bounds, the tab's
 *  visibility, its initial configure). `serial` is its xdg_surface
 *  serial; `width`×`height` the size it asks (window geometry px; 0 = the
 *  app decides); the states it carried, as the app was told them (an app
 *  on an older xdg_wm_base is not told the newer ones: tiled from v2,
 *  suspended from v6). `cause` is the token requestResize / setMaximized /
 *  setFullscreen / setTiled returned for the call that made it, 0 for
 *  anything else (and in a session's scene replay).
 *
 *  Matching a size change to your request: keep the serial of the
 *  configure whose `cause` is your call's token. The app has answered it
 *  once an AckedEvent for the window names a serial ≥ it (an app acks
 *  only the latest configure it has seen, so a later serial answers yours
 *  too; serials grow per app connection, as u32s); the commit events that
 *  follow show the size it chose (an app may round: foot to whole cells).
 *  A call that changes nothing configures nothing and its token never
 *  comes back (requestResize on a maximized window, setTiled with the
 *  same edges and no size, a window not mapped yet). */
                                 
                    
               
                  
                 
                
                 
                     
                      
                     
                     
                    
                
                
 
/** A commit of the toplevel applied a configure it acked since its last
 *  commit (xdg_surface.ack_configure, then wl_surface.commit): `serial`
 *  (ConfigureEvent.serial) and the size that configure asked (0 = the app
 *  decides). It precedes the commit events of that commit. A configure
 *  acked later than one the window's previous AckedEvent named answers
 *  every request before it too. Also in a session's scene replay (the last
 *  one per window). */
                                                                                                                           
/** xdg_toplevel.move: start an interactive move grab. */
                                                                          
/** xdg_toplevel.resize: edges bitmask 1 top, 2 bottom, 4 left, 8 right. */
                                                                                             
/** The toplevel was maximized or unmaximized (its request or setMaximized):
 *  a maximized window's box sits at the output's origin and fills it. It
 *  can also be fullscreen, which wins while it lasts. */
                                                                                                      
/** The toplevel went fullscreen or back (xdg_toplevel.set_fullscreen /
 *  unset_fullscreen or setFullscreen): its box fills the output, above the
 *  other windows, centred on black when it is smaller (the spec's border
 *  fill), clipped when larger. Back from fullscreen it is maximized again
 *  if it still is (CommitEvent.maximized), else where it was. Move/resize
 *  requests are ignored meanwhile. */
                                                                                                           
/** The toplevel was minimized (xdg_toplevel.set_minimized or setMinimized)
 *  or restored (setMinimized(…, false) — the app has no way back). The core
 *  has already taken the pointer and keyboard from it (and ended a pointer
 *  lock, and dismissed its popups): hide its window and hand keyboard focus
 *  to another one. Restored: show it, raise it, focus it. While minimized
 *  its frame callbacks wait (stream links; over a WebSocket the relay keeps
 *  firing them), its presentation feedback is discarded and a v6 client is
 *  `suspended`. */
                                                                                                      
/** wl_data_device.start_drag: a dnd session began; icon = icon surface or 0.
 *  Drive it with dragMotion/dragDrop/dragCancel until 'drag-end'. */
                                                                                                   
/** The dnd session ended (dropped, cancelled, or the source died). */
                                                  
/** What the app under the embedder's own drag (Engine.dragBegin) would do
 *  with a drop changed: DND_COPY, DND_MOVE, or 0 (no app there, it did not
 *  accept, or no common action). 0 again when the drag ends. */
                                                                        

/** wl_data_device_manager dnd actions (Engine.dragBegin, dragAction). */
export const DND_COPY = 1;
export const DND_MOVE = 2;

/** A motion's relative part (zwp_relative_pointer_v1.relative_motion):
 *  the movement in logical px, unclipped by surface or screen edges and
 *  undisturbed by a lock or confinement (the browser's movementX/Y).
 *  `dxUnaccel`/`dyUnaccel` default to dx/dy (the browser has one stream);
 *  `time` is µs on the motion's clock (default: the motion's time × 1000). */
                                                                                                                 

/** Whether surface-local point (x, y) is in an input region
 *  (InputRegionEvent.region; null = the whole surface). Bounds against the
 *  surface itself are the caller's. */
/** What readSelection (readSelectionText, wland/headless readClipboard)
 *  rejects with, and what's logged when setSelection is refused, on a link
 *  whose relay can't bridge the clipboard (Engine.selectionBridged() false:
 *  no FEATURE selection_cache, e.g. wlandr 0.1.0). */
export const NO_SELECTION_BRIDGE         = 'relay does not support clipboard bridging (no FEATURE selection_cache: wlandr 0.1.0?)';

/** The clipboard types plain text goes by, best first: what a text read
 *  asks the app for (the first one its selection offers) and what a text
 *  selection the embedder sets offers (wl-copy's set, all UTF-8). */
export const TEXT_MIMES                    = ['text/plain;charset=utf-8', 'UTF8_STRING', 'text/plain', 'TEXT', 'STRING'];

/** The clipboard selection as UTF-8 text (Engine.readSelection with the
 *  best text type it offers), or null: no text in it, too large, timed
 *  out. A malformed sequence decodes to U+FFFD. Rejects with
 *  Error(NO_SELECTION_BRIDGE) on a link whose relay can't read it. */
export async function readSelectionText(engine        , options                                          )                         {
  if (engine.selectionBridged() === false) throw new Error(NO_SELECTION_BRIDGE);
  const offered = engine.selection().mimes;
  const mime = TEXT_MIMES.find((m) => offered.includes(m));
  if (!mime) return null;
  const bytes = await engine.readSelection(mime, options);
  return bytes ? new TextDecoder().decode(bytes) : null;
}

/** Make `text` the clipboard selection (Engine.setSelection under every
 *  TEXT_MIMES type, one copy); '' or null clears the embedder's own. */
export function setSelectionText(engine        , text               )          {
  if (!text) return engine.setSelection(null);
  const data                         = {};
  for (const m of TEXT_MIMES) data[m] = text;
  return engine.setSelection(data);
}

export function inRegion(region                   , x        , y        )          {
  if (!region) return true;
  for (let i = 0; i + 3 < region.length; i += 4) {
    if (x >= region[i] && y >= region[i + 1] && x < region[i] + region[i + 2] && y < region[i + 1] + region[i + 3]) return true;
  }
  return false;
}

/** A window's surfaces bottom to top, as Wayland stacks them: from the
 *  root, each surface with what hangs from it — its subsurfaces placed
 *  below it (`z` < 0, each with its own subtree), the surface, its
 *  subsurfaces above it (`z` > 0, or 0/absent), then its popups — so a
 *  popup is above its parent and all of that parent's subsurfaces, and a
 *  popup's subsurfaces are above (or below) the popup but under its child
 *  popups. Subsurfaces go by `z` (CommitEvent.z), then `seq`; popups by
 *  `seq`. `parent` 0 or not among `nodes` hangs from the root. Surfaces
 *  the walk doesn't reach (no root among them) come last, in `seq` order. */
export function stackOrder                                                                                      (nodes              , root        )      {
  const by = new Map           ();
  for (const n of nodes) by.set(n.surface, n);
  const kids = new Map             ();
  for (const n of nodes) {
    if (n.surface === root) continue;
    const p = n.parent && n.parent !== n.surface && by.has(n.parent) ? n.parent : root;
    let list = kids.get(p);
    if (!list) kids.set(p, list = []);
    list.push(n);
  }
  const out      = [];
  const seen = new Set        ();
  // siblings bottom to top: subsurfaces by z, then popups, each by seq
  const below = (n   ) => n.role !== ROLE_POPUP && (n.z ?? 0) < 0;
  const order = (a   , b   ) => {
    const pa = a.role === ROLE_POPUP ? 1 : 0, pb = b.role === ROLE_POPUP ? 1 : 0;
    return pa - pb || (pa ? 0 : (a.z ?? 0) - (b.z ?? 0)) || a.seq - b.seq;
  };
  const visit = (n   ) => {
    if (seen.has(n.surface)) return; // (a cycle)
    seen.add(n.surface);
    const list = (kids.get(n.surface) || []).slice().sort(order);
    for (const k of list) if (below(k)) visit(k);
    out.push(n);
    for (const k of list) if (!below(k)) visit(k);
  };
  const top = by.get(root);
  if (top) visit(top);
  else for (const k of (kids.get(root) || []).slice().sort(order)) visit(k);
  for (const n of [...nodes].sort((a, b) => a.seq - b.seq)) if (!seen.has(n.surface)) visit(n);
  return out;
}

// --- implementation ---------------------------------------------------------

// wp_cursor_shape_device_v1.shape (1..34) → CSS cursor name. The enum was
// designed to mirror CSS, so most map 1:1. Shape 0 (the pointer left) maps
// to '' = default.
const CURSORS = [
  '', 'default', 'context-menu', 'help', 'pointer', 'progress',
  'wait', 'cell', 'crosshair', 'text', 'vertical-text',
  'alias', 'copy', 'move', 'no-drop', 'not-allowed',
  'grab', 'grabbing', 'e-resize', 'n-resize', 'ne-resize',
  'nw-resize', 's-resize', 'se-resize', 'sw-resize', 'w-resize',
  'ew-resize', 'ns-resize', 'nesw-resize', 'nwse-resize',
  'col-resize', 'row-resize', 'all-scroll', 'zoom-in', 'zoom-out',
];

const SURFACE_DESTROYED = 0xffffffff;
const BACKPRESSURE_BYTES = 256 * 1024;

// STREAM.md frame types the engine handles itself (the rest go to the core)
const FRAME_BUFFER = 0x02;
const FRAME_CONN_OPEN = 0x03;
const FRAME_CONN_CLOSE = 0x04;
const FRAME_BUFFER_LZ = 0x07;
const FRAME_HANDLE_OPEN = 0x08;
const FRAME_COMMIT = 0x0a;
const FRAME_FEATURE = 0x0c;
const FEATURE_SESSION = 4;
const BUFFER_HEADER = 21; // type + conn + surface + width + height + n_rects
const NOTICE_WORDS = 14;  // wland_commit_notice's fixed words (wasm.zig)
const EMPTY = new Uint8Array(0);
const WL_SHM_ARGB8888 = 0;

const fixed = (v        ) => Math.round(v * 256); // wl_fixed 24.8
const thenable =    (v                    )                      =>
  v !== null && typeof v === 'object' && typeof (v                  ).then === 'function';

/** A handle the relay announced: its token once open() returned one. */
                                                                                 
/** A COMMIT being read through the buffer source. */
                         
                                                
                                                                
                                   
 
/** The buffer a 'gpu' commit names: exactly one of the two (CommitEvent). */
                                                                                                   
/** A pending motion: the newest position, the relative parts summed. */
                                                                                                                                      

const MAX_KEYMAP = 1 << 20; // core/src/compositor.zig max_keymap_len

// a keymap text the core takes, read (parseKeymap throws for one it can't)
function checkKeymap(text        )             {
  if (typeof text !== 'string') throw new TypeError('wland: keymap must be a string');
  if (text.includes('\0')) throw new Error('wland: keymap has a NUL in it');
  if (new TextEncoder().encode(text).length > MAX_KEYMAP) throw new Error('wland: keymap over 1 MiB');
  return parseKeymap(text);
}

export async function createEngine(options               )                  {
  const { link, onEvent } = options;
  if (!link) throw new Error('createEngine: options.link is required');
  if (typeof onEvent !== 'function') throw new Error('createEngine: options.onEvent is required');
  const buffers = options.buffers || null;
  const gpu = options.gpu || null;
  // wland_set_gpu_source's mask: bit 0 a virtgpu resolver, bit 1 an
  // external one (what the compositor may offer apps)
  const gpuMask = (gpu && typeof gpu.resolve === 'function' ? 1 : 0) |
    (gpu && typeof gpu.resolveExternal === 'function' ? 2 : 0);
  let gpuWarned = false, extWarned = false; // the no-resolver errors, once per link each
  // `${conn}:${surface}` of surfaces whose last COMMIT showed nothing new
  // (no image resolved, a failed read, a broken handle) though the relay
  // believes it did: their next COMMIT is presented whole, whatever damage
  // the relay sent — a consumer copying just the damaged rects would paint
  // them over stale content. (A surface's first COMMIT and one after a
  // resize are whole already: the relay's rule, STREAM.md COMMIT "Damage".)
  const stale = new Set        ();
  // `${conn}:${surface}` → the subsurfaces and popups as last placed (their
  // commit's x/y/z, or a 'position' since): after a link message that may
  // have moved or restacked one (the core's positions-dirty flag: a
  // set_position, a parent's commit, a popup's reposition, …) their
  // positions are read again (reposition)
  const placed = new Map                                                                            ();
  const wantRgba = !!options.rgba;

  const dec = new TextDecoder();
  const enc = new TextEncoder();
  const stats = { bytesIn: 0, bytesOut: 0, commits: 0, motions: 0, sentMotions: 0, backpressured: 0 };

  // output state, kept so it can be set before the link opens and re-applied
  // when it does (wland_init resets the compositor)
  const output = { scale: 1, scale120: 120, width: 0, height: 0, suspended: false };
  const decorations = options.decorations === 'server' ? 1 : 0;
  // setBounds: [width, height, decoratedWidth, decoratedHeight], 0 = unset
  const bounds = [0, 0, 0, 0];
  // the lock state the next link's compositor starts from (bit 0 Caps Lock,
  // bit 1 NumLock): the embedder's last keyboardLocks, or the core's state
  // as the last link closed (the lock keys toggle it there); -1 none
  let locks = -1;
  // the embedder's keymap (EngineOptions.keymap, setKeymap; null: the
  // core's built-in), and the built-in's reading once asked for
  let keymap                    = options.keymap != null ? checkKeymap(options.keymap) : null;
  let builtinKeymap                    = null;
  let live = false; // link open and compositor initialised
  let disposed = false;
  const conns = new Set        (); // app conns the core holds (CONN_OPEN seen, not yet closed)
  const touchConns = new Set        (); // conns with a wl_touch ('touch-bound')
  // the clipboard selection as the core last reported it, and the bytes of
  // the embedder's own (setSelection) while it is the selection
  let selection                                    = { conn: 0, mimes: [] };
  let ownSelection                                 = null;
  // the embedder's own drag's action as the core last told it (dragAction)
  let dragAct = 0;
  // readSelection calls waiting for the relay's answer, by read id
  const selectionReads = new Map                                                                                           ();
  let nextRead = 1;
  // this link's relay bridges the clipboard (wasm.zig wland_selection_bridged,
  // read after each run of frames until known; null: not yet), and whether
  // NO_SELECTION_BRIDGE was logged on it
  let bridge                 = null;
  let noBridgeLogged = false;
  // this link offers wland_external_buffer_manager_v1 (wasm.zig
  // wland_external_buffers, read alongside the bridge until known)
  let extBuffers                 = null;
  // the core the engine talks to: the wasm's exports (core/src/wasm.zig),
  // or on a session link the remote core (remote-core.ts: the relay's
  // compositor behind the same shape); `real` is always the wasm's
  let ex             ;
  let real             ;
  // this link's session (FEATURE session; null: passthrough or not known
  // yet), whether a frame other than FEATURE has arrived on it (FEATUREs
  // are first: a session one after that is too late), and whether a
  // session frame on a passthrough link was logged
  let session                        = null;
  let linkSettled = false;
  let strayLogged = false;

  // --- event dispatch: queue while the core runs, drain when it returns ---
  const queue          = [];
  let depth = 0;
  let draining = false;
  // a throwing handler must not cut the dispatch short (or unwind the core):
  // report it asynchronously and carry on
  const dispatch = (ev       ) => {
    try { onEvent(ev); } catch (e) { queueMicrotask(() => { throw e; }); }
  };
  const emit = (ev       ) => {
    if (disposed) return;
    if (depth > 0 || draining) queue.push(ev);
    else dispatch(ev);
  };
  const log = (line        ) => emit({ type: 'log', line });
  function drain() {
    if (draining) return;
    draining = true;
    // handlers may call back in (run → drain is then a no-op) and append;
    // the loop picks those up in order
    for (let i = 0; i < queue.length; i++) dispatch(queue[i]);
    queue.length = 0;
    draining = false;
  }
  // every call into the core goes through here
  function run                     (fn                         , ...args   ) {
    depth++;
    try { fn(...args); } finally { depth--; }
    if (depth === 0) {
      drain();
      if (inbox.length) pump(); // a message arrived while the core ran
    }
  }

  const str = (ptr        , len        ) => dec.decode(new Uint8Array(ex.memory.buffer, ptr, len));

  // --- buffer handles (STREAM.md HANDLE_OPEN / HANDLE_CLOSE) ---------------
  // handle_id → {conn, size, token, ok}. ok = false: broken (never opened, or
  // its open failed); kept so COMMITs naming it are told apart from unknown
  // ones in the log and HANDLE_CLOSE can forget it.
  const handles = new Map                     ();
  let gen = 0;       // link generation: bumped on close, voids pending promises
  let stall = false; // a buffer-source promise is pending: frames wait

  // Reads whose promise is pending: their token is not closed under them — a
  // close that comes meanwhile (the link closing, dispose) waits until the
  // read settles. Frames stall meanwhile, so at most one per link; a read
  // of a closed link may still be pending while the next link's is.
  const reading = new Set                                    (); // close: a close is waiting

  function closeToken(token         ) {
    for (const rd of reading) if (rd.token === token) { rd.close = true; return; }
    // exactly once per token open() returned; close never throws by contract
    try { buffers .close(token); } catch (e) { emit({ type: 'error', detail: `buffer source close: ${e}` }); }
  }
  function broken(h             , handle        , why        ) {
    h.ok = false;
    emit({ type: 'error', detail: `buffer handle ${handle} (conn ${h.conn}): ${why}` });
  }
  function closeHandles(match                             ) {
    for (const [id, h] of handles) {
      if (!match(h)) continue;
      handles.delete(id);
      if (h.ok) closeToken(h.token);
    }
  }

  // Called by the core while it processes HANDLE_OPEN: open the handle now
  // (a COMMIT naming it may follow in the same message). kind 1 kwshm (a =
  // export id), 2 procfd (a = pid, b = fd), 0 unusable (a = the raw kind).
  function handleOpen(conn        , handle        , kind        , a        , b        , offset        , size        ) {
    const old = handles.get(handle); // ids are never reused; if a relay does, the token still closes once
    if (old && old.ok) closeToken(old.token);
    const h              = { conn, size, token: undefined, ok: false };
    handles.set(handle, h);
    if (kind !== 1 && kind !== 2) return broken(h, handle, `unusable (kind ${a}, or bad handle bytes)`);
    if (!buffers) return broken(h, handle, `kind ${kind === 1 ? 'kwshm' : 'procfd'} from the relay, but this engine has no buffer source`);
    const desc               = kind === 1 ? { kind: 'kwshm', id: a, size } : { kind: 'procfd', pid: a, fd: b, offset, size };
    let r         ;
    try { r = buffers.open(desc, conn); } catch (e) { return broken(h, handle, `open failed: ${e}`); }
    if (!thenable(r)) { h.token = r; h.ok = true; return; }
    const g = gen;
    stall = true;
    r.then((token) => {
      if (g !== gen) { closeToken(token); return; } // the link closed meanwhile
      h.token = token;
      h.ok = true;
      resume();
    }, (e) => {
      if (g !== gen) return;
      broken(h, handle, `open failed: ${e}`);
      resume();
    });
  }

  const imports              = {
    env: {
      // a copy: links may queue or transfer it, wasm memory is reused
      js_send: (ptr, len) => sendOut(new Uint8Array(ex.memory.buffer, ptr, len).slice()),
      // wasm passes u32 args as i32: 0xffffffff arrives as -1, hence >>> 0
      // (conn ids are u32 everywhere else: the frames, the caller's calls)
      js_log: (ptr, len) => log(str(ptr, len)),
      js_set_title: (conn, surface, ptr, len) =>
        emit({ type: 'title', conn: conn >>> 0, surface, title: str(ptr, len) }),
      js_set_app_id: (conn, surface, ptr, len) =>
        emit({ type: 'app-id', conn: conn >>> 0, surface, appId: str(ptr, len) }),
      js_size_limits: (conn, surface, minW, minH, maxW, maxH) =>
        emit({ type: 'size-limits', conn: conn >>> 0, surface, minW, minH, maxW, maxH }),
      js_decoration: (conn, surface, decorated) =>
        emit({ type: 'decoration', conn: conn >>> 0, surface, decorated: decorated !== 0 }),
      js_configure: (conn, surface, serial, width, height, states, cause) =>
        emit({ type: 'configure', conn: conn >>> 0, surface, serial: serial >>> 0, width, height,
               maximized: (states & 1) !== 0, fullscreen: (states & 2) !== 0, activated: (states & 4) !== 0,
               suspended: (states & 8) !== 0, tiled: (states >>> 4) & 15, cause: cause >>> 0 }),
      js_acked: (conn, surface, serial, width, height) =>
        emit({ type: 'acked', conn: conn >>> 0, surface, serial: serial >>> 0, width, height }),
      js_conn_close: (conn) => {
        conn >>>= 0;
        conns.delete(conn);
        touchConns.delete(conn);
        for (const key of stale) if (key.startsWith(`${conn}:`)) stale.delete(key);
        for (const key of placed.keys()) if (key.startsWith(`${conn}:`)) placed.delete(key);
        if (pending && pending.conn === conn) pending = null;
        closeHandles((h) => h.conn === conn);
        emit({ type: 'disconnect', conn });
      },
      js_surface_event: (conn, surface, value) => {
        conn >>>= 0;
        if (value >>> 0 === SURFACE_DESTROYED) {
          stale.delete(`${conn}:${surface}`);
          placed.delete(`${conn}:${surface}`);
          emit({ type: 'destroy', conn, surface });
        } else {
          if (value !== ROLE_SUBSURFACE && value !== ROLE_POPUP) placed.delete(`${conn}:${surface}`);
          const root = ex.wland_surface_root(conn, surface);
          emit({ type: 'surface', conn, surface, role: value        , root,
                 parent: ex.wland_surface_parent(conn, surface) >>> 0, z: ex.wland_surface_z(conn, surface) });
        }
      },
      js_cursor_shape: (conn, shape) =>
        emit({ type: 'cursor', conn: conn >>> 0, cursor: CURSORS[shape] ?? 'default', surface: 0, hotspotX: 0, hotspotY: 0 }),
      js_cursor_surface: (conn, surface, hotspotX, hotspotY) =>
        emit({ type: 'cursor', conn: conn >>> 0, cursor: surface ? 'default' : 'none', surface: surface >>> 0, hotspotX, hotspotY }),
      js_text_input: (conn, active, x, y, width, height) =>
        emit({ type: 'text-input', conn: conn >>> 0, active: active !== 0, x, y, width, height }),
      js_pointer_lock: (conn, surface) => emit({ type: 'pointer-lock', conn: conn >>> 0, surface: surface >>> 0 }),
      js_touch_bound: (conn, bound) => {
        conn >>>= 0;
        if (bound) touchConns.add(conn); else touchConns.delete(conn);
        emit({ type: 'touch-bound', conn, bound: bound !== 0 });
      },
      js_input_region: (conn, surface, infinite, ptr, n) =>
        emit({ type: 'input-region', conn: conn >>> 0, surface,
               region: infinite ? null : new Int32Array(ex.memory.buffer, ptr, n * 4).slice() }),
      js_drag_action: (action) => {
        dragAct = action >>> 0;
        emit({ type: 'drag-action', action: dragAct });
      },
      js_interactive: (conn, surface, kind, value) => {
        conn >>>= 0;
        switch (kind) {
          case 0: emit({ type: 'move', conn, surface }); break;
          case 1: emit({ type: 'resize', conn, surface, edges: value }); break;
          case 2: emit({ type: 'maximize', conn, surface, maximized: true }); break;
          case 3: emit({ type: 'maximize', conn, surface, maximized: false }); break;
          case 4: emit({ type: 'drag-start', conn, surface, icon: value }); break;
          case 5: emit({ type: 'drag-end' }); break;
          case 6: emit({ type: 'fullscreen', conn, surface, fullscreen: true }); break;
          case 7: emit({ type: 'fullscreen', conn, surface, fullscreen: false }); break;
          case 8: emit({ type: 'minimize', conn, surface, minimized: true }); break;
          case 9: emit({ type: 'minimize', conn, surface, minimized: false }); break;
        }
      },
      js_selection: (conn, ptr, len) => {
        conn >>>= 0;
        const mimes = len ? str(ptr, len).split('\0') : [];
        if (conn !== 0 || !mimes.length) ownSelection = null; // an app's now, or cleared
        selection = { conn, mimes };
        emit({ type: 'selection', conn, mimes: [...mimes] });
      },
      js_selection_data: (id, status, ptr, len) => {
        const rd = selectionReads.get(id >>> 0);
        if (!rd) return; // timed out, or a read of an earlier link
        selectionReads.delete(id >>> 0);
        clearTimeout(rd.timer);
        rd.resolve(status === 0 ? new Uint8Array(ex.memory.buffer, ptr, len).slice() : null);
      },
      js_handle_open: (conn, handle, kind, a, b, offset, size) =>
        handleOpen(conn >>> 0, handle >>> 0, kind, a >>> 0, b >>> 0, offset, size),
      // unknown, broken or another conn's: ignored (STREAM.md HANDLE_CLOSE)
      js_handle_close: (conn, handle) => {
        const h = handles.get(handle >>> 0);
        if (!h || h.conn !== conn >>> 0) return;
        handles.delete(handle >>> 0);
        if (h.ok) closeToken(h.token);
      },
    },
  };

  // engine → relay: frames the core made (js_send) or the remote core's CALLs
  function sendOut(bytes                         ) {
    if (!live) return;
    stats.bytesOut += bytes.length;
    link.send(bytes);
  }

  ex = real = await instantiate(options.wasm ?? new URL('wland.wasm', import.meta.url), imports);
  const version = ex.wland_version();

  // FEATURE session (the link's first message): from here the compositor
  // is the relay's. The remote core stands in for the wasm's, and the
  // attach goes out as CALLs — init first (it is what asks the relay for
  // the scene), then what onOpen gave the local core.
  function enterSession(id        ) {
    session = { id };
    ex = createRemoteCore({
      real, env: imports.env, send: sendOut, frameLen, log,
      synced: () => emit({ type: 'synced' }),
      locks: real.wland_keyboard_locks_state(),
    });
    bridge = true; // a session relay bridges the clipboard (its core does)
    extBuffers = false; // and never offers external buffers
    // (a keymap of its own: init says one follows, else the relay's core
    // goes back to the built-in)
    run(ex.wland_init, output.scale, output.scale120, decorations, keymap ? 1 : 0);
    // virtgpu only: the session profile has no external buffers (and a
    // session relay reads the word as one flag)
    run(ex.wland_set_gpu_source, gpuMask & 1);
    if (output.width > 0 && output.height > 0) run(ex.wland_desktop_size, output.width, output.height);
    if (bounds.some((v) => v > 0)) run(ex.wland_set_bounds, bounds[0], bounds[1], bounds[2], bounds[3]);
    if (output.suspended) run(ex.wland_set_suspended, 1);
    if (locks >= 0) run(ex.wland_keyboard_locks, locks);
    if (keymap) applyKeymap();
  }

  // one reusable region of wasm memory for bytes JS hands the core (frame
  // spans, BUFFER_LZ input, COMMIT frames). Pointers survive memory.grow;
  // views do not, so callers take a fresh view after every call that may
  // allocate.
  let scratch = 0, scratchLen = 0;
  function toWasm(src            , start        , end        )         {
    const len = end - start;
    if (len > scratchLen) {
      if (scratch) ex.wland_free(scratch, scratchLen);
      scratchLen = Math.max(len, scratchLen * 2, 64 * 1024);
      scratch = ex.wland_alloc(scratchLen);
      if (!scratch) { scratchLen = 0; log('wland_alloc failed'); return 0; }
    }
    new Uint8Array(ex.memory.buffer, scratch, len).set(src.subarray(start, end));
    return scratch;
  }

  // --- commits -------------------------------------------------------------
  // The one place a commit event is built, for every pixel frame: BUFFER /
  // BUFFER_LZ ('rgba' packed per rect) and COMMIT (read through the buffer
  // source: 'bgra'/'bgrx' strided, or 'rgba' when options.rgba).
  function commit(conn        , surface        , width        , height        , format             ,
    stride        , damage            , pixels            , extra                                ) {
    // surface sizes make up the window geometry read below
    ex.wland_note_buffer_size(conn, surface, width, height);
    // the commit's WIRE frame was processed first (STREAM.md ordering), so
    // these read the state this buffer belongs with
    let logicalWidth = ex.wland_surface_view_w(conn, surface);
    let logicalHeight = ex.wland_surface_view_h(conn, surface);
    if (!(logicalWidth > 0 && logicalHeight > 0)) {
      const s = ex.wland_surface_scale(conn, surface) || 1;
      logicalWidth = width / s;
      logicalHeight = height / s;
    }
    stats.commits++;
    // a GPU commit with no image leaves the consumers' content stale: the
    // next COMMIT is whole; any other brings the content up to date
    if (format === 'gpu' && (!extra || extra.image == null)) stale.add(`${conn}:${surface}`);
    else stale.delete(`${conn}:${surface}`);
    const root = ex.wland_surface_root(conn, surface);
    const state = ex.wland_toplevel_state(conn, root); // bits: maximized, fullscreen, minimized
    const g = new Int32Array(ex.memory.buffer, ex.wland_window_geometry(conn, root), 4);
    const role = ex.wland_surface_role(conn, surface)        ;
    const x = ex.wland_surface_abs_x(conn, surface), y = ex.wland_surface_abs_y(conn, surface);
    const z = ex.wland_surface_z(conn, surface);
    if (role === ROLE_SUBSURFACE || role === ROLE_POPUP) placed.set(`${conn}:${surface}`, { conn, surface, x, y, z });
    else placed.delete(`${conn}:${surface}`);
    emit({
      type: 'commit', conn, surface,
      role,
      root,
      parent: ex.wland_surface_parent(conn, surface) >>> 0,
      z,
      geometry: { x: g[0], y: g[1], width: g[2], height: g[3] },
      x,
      y,
      maximized: (state & 1) !== 0,
      fullscreen: (state & 2) !== 0,
      minimized: (state & 4) !== 0,
      width, height, logicalWidth, logicalHeight,
      format, stride, damage, pixels,
      ...extra,
    });
  }

  // the subsurfaces and popups whose position or place among their
  // siblings changed since they were last placed (another surface's commit
  // moved or restacked them): 'position' events. Only when the core says
  // something they hang on changed since it last asked.
  function reposition() {
    if (!ex.wland_take_positions_dirty()) return;
    let place                    = null; // x, y, z at a fixed address
    for (const p of placed.values()) {
      const at = ex.wland_surface_place(p.conn, p.surface);
      if (!place || place.buffer !== ex.memory.buffer) place = new Int32Array(ex.memory.buffer, at, 3);
      const x = place[0], y = place[1], z = place[2];
      if (x === p.x && y === p.y && z === p.z) continue;
      p.x = x;
      p.y = y;
      p.z = z;
      emit({ type: 'position', conn: p.conn, surface: p.surface, x, y, z });
    }
  }

  // BUFFER (0x02) at `base` of a DataView: canvas-ready RGBA packed per rect
  function commitBuffer(dv          , base        ) {
    const conn = dv.getUint32(base + 1, true), surface = dv.getUint32(base + 5, true);
    const width = dv.getUint32(base + 9, true), height = dv.getUint32(base + 13, true);
    const n = dv.getUint32(base + 17, true);
    // rects sit at an arbitrary byte offset: copy them (tiny) into an
    // aligned array the event owns
    const damage = new Int32Array(n * 4);
    for (let i = 0; i < n * 4; i++) damage[i] = dv.getInt32(base + BUFFER_HEADER + i * 4, true);
    let len = 0;
    for (let i = 0; i < n; i++) len += damage[i * 4 + 2] * damage[i * 4 + 3] * 4;
    const pixOff = base + BUFFER_HEADER + n * 16;
    if (pixOff + len > dv.byteLength || damage.some((v, i) => i % 4 >= 2 && v <= 0)) {
      log(`bad BUFFER frame c${conn}s${surface}: ${n} rects, ${len} bytes`);
      return;
    }
    commit(conn, surface, width, height, 'rgba', 0, damage,
      new Uint8Array(dv.buffer, dv.byteOffset + pixOff, len));
  }

  // BUFFER_LZ: inflate inside wasm into a raw BUFFER frame (in wasm memory),
  // then present that. Synchronous, so ordering vs WIRE frames holds.
  function commitCompressed(bytes            , off        , len        ) {
    const ptr = toWasm(bytes, off, off + len);
    if (!ptr) return;
    const out = ex.wland_decode_buffer(ptr, len);
    // read memory.buffer AFTER decode: growing memory replaces it
    if (out) commitBuffer(new DataView(ex.memory.buffer), out);
    else log('BUFFER_LZ decode failed');
  }

  // COMMIT (0x0a): decode in the core, read the damaged bytes through the
  // buffer source (view, else readv, else read), present, ACK. Exactly one
  // ACK per notice; a notice that cannot be presented is ACKed right away.
  let stage = new Uint8Array(0); // handle reads land here; reused across commits
  let asyncSource = false;       // the source has answered a read with a promise
  let wstage = 0, wstageLen = 0; // wasm region for the rgba swizzle; reused

  const ack = (conn        , serial        ) => run(ex.wland_commit_ack, conn, serial);

  function onCommit(bytes            , off        , len        ) {
    const ptr = toWasm(bytes, off, off + len);
    const p = ptr ? ex.wland_commit_notice(ptr, len) : 0;
    if (!p) { log(`bad COMMIT frame (${len} bytes): not acked`); return; }
    const w = new Uint32Array(ex.memory.buffer, p, NOTICE_WORDS);
    const conn = w[0], surface = w[1], serial = w[2], kind = w[3], n = w[4];
    if (kind !== 1 && kind !== 2 && kind !== 3) return missed(conn, surface, serial); // unknown kind / invalid: core logged why
    let damage            ;
    if (stale.has(`${conn}:${surface}`)) {
      // the buffer's size: shm 7, 8; virtgpu 6, 7; external 7, 8
      damage = kind === 2 ? Int32Array.of(0, 0, w[6], w[7]) : Int32Array.of(0, 0, w[7], w[8]);
    } else damage = new Int32Array(ex.memory.buffer, p + NOTICE_WORDS * 4, n * 4).slice();
    if (kind === 2) {
      const ref         = {
        kind: 'virtgpu', resource: w[5], width: w[6], height: w[7], format: w[8], flags: w[9],
        offset: w[10], stride: w[11], modifier: (BigInt(w[13]) << 32n) | BigInt(w[12]),
      };
      return gpuCommit(conn, surface, serial, { gpu: ref }, damage);
    }
    if (kind === 3) {
      // (Uint32Array words: never negative, so the bigint halves are exact)
      const ref              = {
        id: (BigInt(w[6]) << 32n) | BigInt(w[5]), width: w[7], height: w[8], format: w[9], flags: w[10],
      };
      return gpuCommit(conn, surface, serial, { external: ref }, damage);
    }
    const handle = w[5], offset = w[6], width = w[7], height = w[8], stride = w[9], format = w[10];
    const h = handles.get(handle);
    if (!h || h.conn !== conn || !h.ok) {
      log(`COMMIT c${conn} serial ${serial}: handle ${handle} ${h && h.conn === conn ? 'broken' : 'not open'}, not presented`);
      return missed(conn, surface, serial);
    }
    if (offset + stride * height > h.size) {
      log(`COMMIT c${conn} serial ${serial}: buffer past the end of handle ${handle}, not presented`);
      return missed(conn, surface, serial);
    }
    const size = (height - 1) * stride + width * 4; // what pixel (x,y) indexing needs
    const c                = { conn, surface, serial, width, height, stride, format, damage, size };
    const src = buffers ;
    if (src.view && viewCommit(c, h.token, offset)) return;
    if (!growStage(c)) return;
    if (src.readv) readBatch(c, h.token, offset);
    else readSpans(c, h.token, offset, spansOf(damage, stride, asyncSource), 0);
  }

  // the staging buffer holds at least the commit's extent; false (and the
  // commit ACKed) when that much memory can't be had
  function growStage(c               )          {
    if (stage.length >= c.size) return true;
    try {
      stage = new Uint8Array(Math.max(c.size, Math.ceil(stage.length * 1.5)));
      return true;
    } catch {
      log(`COMMIT c${c.conn} serial ${c.serial}: no memory for ${c.size} bytes, not presented`);
      missed(c.conn, c.surface, c.serial);
      return false;
    }
  }

  // HandleSource.view: the memory in place, synchronously. One view is the
  // commit's pixels as is; several (page runs) have the damaged spans
  // gathered into the staging buffer. Returns false when the source
  // declined (null): read it instead.
  function viewCommit(c               , token         , base        )          {
    let v                                                       ;
    try {
      v = buffers .view (token, base, c.size);
    } catch (e) {
      readFailed(c, e);
      return true;
    }
    if (v == null) return false;
    const views                        = ArrayBuffer.isView(v) ? [v] : v;
    let total = 0;
    for (const part of views) total += part.length;
    if (total !== c.size) {
      readFailed(c, `view: ${total} bytes for a ${c.size}-byte buffer`);
      return true;
    }
    if (views.length === 1) {
      present(c, views[0]);
      return true;
    }
    if (!growStage(c)) return true;
    const spans = spansOf(c.damage, c.stride, false);
    let k = 0, at = 0; // views[k] holds buffer bytes at … at + views[k].length
    for (let i = 0; i < spans.length; i += 2) {
      let pos = spans[i];
      const end = spans[i + 1];
      while (pos < end) {
        while (pos >= at + views[k].length) at += views[k++].length;
        const n = Math.min(end, at + views[k].length) - pos;
        stage.set(views[k].subarray(pos - at, pos - at + n), pos);
        pos += n;
      }
    }
    present(c, stage);
    return true;
  }

  // HandleSource.readv: every span in one call, at most one promise
  function readBatch(c               , token         , base        ) {
    const spans = spansOf(c.damage, c.stride, false);
    const reads               = [];
    for (let i = 0; i < spans.length; i += 2) {
      reads.push({ offset: base + spans[i], dst: stage.subarray(spans[i], spans[i + 1]) });
    }
    let r                      ;
    try {
      r = buffers .readv (token, reads);
    } catch (e) {
      return readFailed(c, e);
    }
    if (!thenable(r)) return present(c, stage);
    pendingRead(c, token, r, () => { present(c, stage); return true; });
  }

  // Read spans[i…] into the staging buffer, then present. Returns true when
  // done (presented or failed), false while a read's promise is pending.
  function readSpans(c               , token         , base        , spans          , i        )          {
    for (; i < spans.length; i += 2) {
      const start = spans[i], end = spans[i + 1];
      let r                      ;
      try {
        r = buffers .read(token, base + start, stage.subarray(start, end));
      } catch (e) {
        readFailed(c, e);
        return true;
      }
      if (thenable(r)) {
        asyncSource = true;
        const next = i + 2;
        pendingRead(c, token, r, () => readSpans(c, token, base, spans, next));
        return false;
      }
    }
    present(c, stage);
    return true;
  }

  // A read's promise is pending: frames stall until it settles, and its
  // token is not closed under it. Then `more` carries on (true when the
  // commit is done, false when it is waiting on another promise).
  function pendingRead(c               , token         , r                   , more               ) {
    const g = gen;
    stall = true;
    const rd = { token, close: false };
    reading.add(rd);
    // true if the token was closed meanwhile (closed now, for good)
    const settled = () => {
      reading.delete(rd); // only this read's record: another link's may be pending
      if (rd.close) closeToken(token);
      return rd.close;
    };
    r.then(() => {
      const closed = settled();
      if (g !== gen) return; // link closed: nothing to present or ACK
      if (closed) readFailed(c, 'handle closed');
      else if (!more()) return;
      resume();
    }, (e) => {
      settled();
      if (g !== gen) return;
      readFailed(c, e);
      resume();
    });
  }

  function readFailed(c               , e         ) {
    log(`COMMIT c${c.conn} serial ${c.serial}: read failed (${e}), not presented`);
    missed(c.conn, c.surface, c.serial);
  }

  // a COMMIT ACKed with nothing dispatched: the surface's next one is whole
  function missed(conn        , surface        , serial        ) {
    stale.add(`${conn}:${surface}`);
    ack(conn, serial);
  }

  // `src` holds the buffer's bytes from its first: the staging buffer, or
  // the source's own memory (one view)
  function present(c               , src            ) {
    const { conn, surface, serial, width, height, damage } = c;
    if (!wantRgba) {
      commit(conn, surface, width, height, c.format === WL_SHM_ARGB8888 ? 'bgra' : 'bgrx', c.stride,
        damage, src.subarray(0, c.size));
    } else {
      const pixels = swizzle(c, src);
      if (pixels) commit(conn, surface, width, height, 'rgba', 0, damage, pixels);
      else stale.add(`${conn}:${surface}`);
    }
    // the commit event's dispatch has returned: the pixels are consumed
    ack(conn, serial);
  }

  // COMMIT kinds virtgpu and external: resolve the buffer through
  // options.gpu (resolve / resolveExternal; a promise stalls the walk, as a
  // buffer-source read does), dispatch the commit with the image, release
  // the image, ACK. No resolver for the kind: the commit still goes out
  // (layout, the ref for scripts) with image null — the other resolver is
  // never asked in its place.
  function gpuCommit(conn        , surface        , serial        , ref          , damage            ) {
    const ext = ref.external;
    if (ext ? !(gpuMask & 2) : !(gpuMask & 1)) {
      if (ext ? !extWarned : !gpuWarned) {
        if (ext) extWarned = true;
        else gpuWarned = true;
        emit({
          type: 'error', detail: ext
            ? 'external buffers (COMMIT kind external) from the relay, but this engine\'s gpu source has no resolveExternal: their surfaces show nothing'
            : 'GPU buffers (COMMIT kind virtgpu) from the relay, but this engine has no gpu source with resolve: their surfaces show nothing',
        });
      }
      return gpuPresent(conn, surface, serial, ref, damage, null);
    }
    const what = ext ? `resolveExternal of id 0x${ext.id.toString(16)}` : `gpu resolve of resource ${ref.gpu .resource}`;
    const info = { conn, surface, damage };
    let r         ;
    try {
      r = ext ? gpu .resolveExternal (ext, info) : gpu .resolve (ref.gpu , info);
    } catch (e) {
      log(`COMMIT c${conn} serial ${serial}: ${what} failed (${e})`);
      r = null;
    }
    if (!thenable(r)) return gpuPresent(conn, surface, serial, ref, damage, r ?? null);
    const g = gen;
    stall = true;
    r.then((image) => {
      // link closed: nothing to present or ACK, but the image is still the
      // embedder's to release (resolve's contract: every image is released)
      if (g !== gen) { if (image != null) gpuRelease(image); return; }
      gpuPresent(conn, surface, serial, ref, damage, image ?? null);
      resume();
    }, (e) => {
      if (g !== gen) return;
      log(`COMMIT c${conn} serial ${serial}: ${what} failed (${e})`);
      gpuPresent(conn, surface, serial, ref, damage, null);
      resume();
    });
  }

  function gpuPresent(conn        , surface        , serial        , ref          , damage            , image         ) {
    const { width, height } = ref.external ?? ref.gpu ;
    commit(conn, surface, width, height, 'gpu', 0, damage, EMPTY, { ...ref, image });
    // the dispatch returned: the image is drawn, the resource no longer read
    if (image !== null) gpuRelease(image);
    ack(conn, serial);
  }

  function gpuRelease(image         ) {
    if (!gpu || !gpu.release) return;
    try { gpu.release(image); } catch (e) { emit({ type: 'error', detail: `gpu source release: ${e}` }); }
  }

  // options.rgba: each damage rect's rows go packed into wasm memory, then
  // wland_swizzle converts them in place to canvas-ready RGBA (alpha forced
  // for XRGB) — the BUFFER layout, so a 2D presenter paints it directly.
  function swizzle(c               , src            )                    {
    const { damage, stride } = c;
    let total = 0;
    for (let i = 0; i < damage.length; i += 4) total += damage[i + 2] * damage[i + 3] * 4;
    if (total > wstageLen) {
      if (wstage) ex.wland_free(wstage, wstageLen);
      wstageLen = Math.max(total, Math.ceil(wstageLen * 1.5));
      wstage = ex.wland_alloc(wstageLen);
      if (!wstage) { wstageLen = 0; log('wland_alloc failed (swizzle)'); return null; }
    }
    const mem = new Uint8Array(ex.memory.buffer); // after the alloc: it may grow memory
    const opaque = c.format === WL_SHM_ARGB8888 ? 0 : 1;
    let out = wstage;
    for (let i = 0; i < damage.length; i += 4) {
      const x = damage[i], y = damage[i + 1], w = damage[i + 2], h = damage[i + 3];
      const row = w * 4, at = y * stride + x * 4;
      if (row === stride) mem.set(src.subarray(at, at + row * h), out);
      else for (let r = 0; r < h; r++) mem.set(src.subarray(at + r * stride, at + r * stride + row), out + r * row);
      ex.wland_swizzle(out, row, out, w, h, opaque);
      out += row * h;
    }
    return new Uint8Array(ex.memory.buffer, wstage, total);
  }

  // --- link messages: an inbox processed strictly in order -----------------
  // inbox[0] is the message being walked, `pos` the next frame in it. Runs of
  // ordinary frames go to the core as one wland_on_frame call; BUFFER,
  // BUFFER_LZ and COMMIT are handled here, between those runs, so their
  // position relative to the WIRE frames is kept. A HANDLE_OPEN ends its run
  // (the core opens it synchronously); when the buffer source answers with a
  // promise the walk stops right there and resumes when it settles.
  const inbox                = [];
  let pos = 0;
  let pumping = false;

  function onMessage(data             ) {
    stats.bytesIn += data.byteLength;
    inbox.push(data);
    pump();
  }

  function resume() {
    stall = false;
    pump();
  }

  function pump() {
    // never inside a core call or a dispatch (an event handler that makes
    // the link deliver synchronously): run() pumps once those return
    if (pumping || stall || depth > 0 || draining) return;
    pumping = true;
    try {
      while (inbox.length && !stall) {
        if (walk(inbox[0])) { inbox.shift(); pos = 0; }
      }
    } finally {
      pumping = false;
    }
  }

  // returns true when the message is done, false when the walk stopped early
  // (a pending promise, or the link closed under it)
  function walk(data             )          {
    const bytes = new Uint8Array(data);
    const dv = new DataView(data);
    const total = data.byteLength;
    const g = gen;
    let off = pos, span = -1;
    const toCore = (end        ) => {
      const p = toWasm(bytes, span, end), n = end - span;
      // (the bridge is known before this run's events go out)
      if (p) run(() => { ex.wland_on_frame(p, n); if (bridge === null || extBuffers === null) noteFeatures(); });
      span = -1;
    };
    while (off < total) {
      const len = frameLen(dv, off, total);
      if (len <= 0 || off + len > total) {
        if (span >= 0) toCore(off);
        log(`bad frame at ${off} (${total}B message): rest dropped`);
        break;
      }
      const t = bytes[off];
      if (t !== FRAME_FEATURE) linkSettled = true;
      if (t === FRAME_BUFFER || t === FRAME_BUFFER_LZ || t === FRAME_COMMIT) {
        if (span >= 0) toCore(off);
        if (g !== gen) return false;
        if (t === FRAME_BUFFER) commitBuffer(dv, off);
        else if (t === FRAME_BUFFER_LZ) commitCompressed(bytes, off, len);
        else onCommit(bytes, off, len);
        off += len;
      } else if (t === FRAME_FEATURE && dv.getUint32(off + 1, true) === FEATURE_SESSION && ex === real) {
        // the FEATUREs before it were the local core's; it and every frame
        // after it are the remote core's
        if (span >= 0) toCore(off);
        if (g !== gen) return false;
        if (linkSettled) log('FEATURE session after the link\'s first frames: ignored (still passthrough)');
        else {
          if (len < 17) log(`FEATURE session with ${len - 9} bytes (wants a u64 id): id 0`);
          enterSession(sessionId(dv, off, len));
        }
        off += len;
      } else if ((t === FRAME_EVENT || t === FRAME_SURFACE || t === FRAME_CALL) && ex === real) {
        // session frames on a passthrough link: no core for them
        if (span >= 0) toCore(off);
        if (!strayLogged) { strayLogged = true; log(`frame type 0x${t.toString(16)} on a passthrough link: skipped`); }
        off += len;
      } else {
        if (span < 0) span = off;
        if (t === FRAME_CONN_OPEN) conns.add(dv.getUint32(off + 1, true));
        off += len;
        if (t === FRAME_HANDLE_OPEN) toCore(off);
      }
      if (g !== gen) return false;
      if (stall) { pos = off; return off >= total; }
    }
    if (span >= 0) toCore(off);
    if (g !== gen) return false;
    if (placed.size) reposition();
    return true;
  }

  // --- pointer motion: coalesced here, next to the link -------------------
  // Only the newest motion is kept; it ships on tick() unless the link's send
  // buffer is backed up (then it waits for a later tick), and always right
  // before any order-sensitive pointer call so the app sees the position
  // first.
  let pending                = null;
  function flushMotion(ordered         ) {
    if (!pending) return;
    if (!ordered && link.bufferedAmount > BACKPRESSURE_BYTES) { stats.backpressured++; return; }
    const m = pending;
    pending = null;
    stats.sentMotions++;
    run(ex.wland_pointer_motion, m.conn, m.time, fixed(m.x), fixed(m.y),
      fixed(m.dx), fixed(m.dy), fixed(m.dxu), fixed(m.dyu), m.utime);
  }
  // a call into the core: dropped unless the compositor is live; pointer
  // calls ship the pending motion first
  const call =                      (fn                         , pointer = false) => (...args   )       => {
    if (!live) return;
    if (pointer) flushMotion(true);
    run(fn, ...args);
  };

  // a configuring window call: run with a fresh token (never 0), which the
  // configure it makes carries back ('configure' events' cause)
  let lastCause = 0;
  const caused = (fn                            )         => {
    if (!live) return 0;
    const t = lastCause = lastCause >= 0x7fffffff ? 1 : lastCause + 1;
    run(fn, t);
    return t;
  };

  function withUtf8(text        , fn                                    ) {
    inWasm(enc.encode(text), fn);
  }
  // `bytes` in wasm memory for the length of `fn` (not called when the
  // allocation fails); `pointer`: an order-sensitive pointer call (the
  // pending motion ships first)
  function inWasm(bytes            , fn                                    , pointer = false) {
    if (pointer) flushMotion(true);
    const size = Math.max(1, bytes.length);
    const ptr = ex.wland_alloc(size);
    if (!ptr) return;
    new Uint8Array(ex.memory.buffer, ptr, bytes.length).set(bytes);
    try { fn(ptr, bytes.length); } finally { ex.wland_free(ptr, size); }
  }

  // setSelection / dragData's packed entries (wasm.zig wland_set_selection):
  // { u32 mime_len, mime, u32 data_len | 0xffffffff (the previous entry's
  // data again), data }, one copy per distinct value; `own` maps each type
  // to its bytes. null: a value that is neither a string nor bytes.
  function packEntries(data                                     )                                                             {
    const groups = new Map                               ();
    for (const [mime, value] of Object.entries(data)) {
      if (typeof value !== 'string' && !(value instanceof Uint8Array)) return null;
      const list = groups.get(value);
      if (list) list.push(mime); else groups.set(value, [mime]);
    }
    const parts               = [];
    const own = new Map                    ();
    const u32 = (n        ) => { const b = new Uint8Array(4); new DataView(b.buffer).setUint32(0, n, true); return b; };
    for (const [value, mimes] of groups) {
      const bytes = typeof value === 'string' ? enc.encode(value) : value;
      mimes.forEach((mime, i) => {
        const m = enc.encode(mime);
        parts.push(u32(m.length), m);
        if (i === 0) parts.push(u32(bytes.length), bytes); else parts.push(u32(0xffffffff));
        own.set(mime, bytes.slice());
      });
    }
    let total = 0;
    for (const p of parts) total += p.length;
    const out = new Uint8Array(total);
    let off = 0;
    for (const p of parts) { out.set(p, off); off += p.length; }
    return { bytes: out, own };
  }

  // the link's callbacks; none of them does anything once disposed (a link
  // without close() may still call them)
  const callbacks                = {
    onOpen() {
      if (disposed) return;
      if (live) saveLocks(); // a link that opens again without closing first
      live = true;
      // every link starts as passthrough, on the local core, until its
      // FEATURE frames say otherwise
      ex = real;
      session = null;
      linkSettled = false;
      strayLogged = false;
      selection = { conn: 0, mimes: [] }; // wland_init: a fresh compositor
      ownSelection = null;
      dragAct = 0;
      bridge = null; // (its relay's FEATURE frames decide again)
      noBridgeLogged = false;
      extBuffers = null; // (likewise)
      gpuWarned = extWarned = false;
      stale.clear();
      placed.clear();
      touchConns.clear();
      // what the compositor may offer, before the FEATURE frames that come
      // next: no virtgpu resolver — a relay whose dmabufs are GPU resources
      // gets no linux-dmabuf, so GPU clients use wl_shm; no external one —
      // no wland_external_buffer_manager_v1
      run(ex.wland_set_gpu_source, gpuMask);
      run(ex.wland_init, output.scale, output.scale120, decorations);
      if (output.width > 0 && output.height > 0) run(ex.wland_desktop_size, output.width, output.height);
      if (bounds.some((v) => v > 0)) run(ex.wland_set_bounds, bounds[0], bounds[1], bounds[2], bounds[3]);
      if (output.suspended) run(ex.wland_set_suspended, 1);
      if (locks >= 0) run(ex.wland_keyboard_locks, locks);
      if (keymap) applyKeymap(); // (wland_init starts from the built-in)
      emit({ type: 'open' });
    },
    onMessage(data) {
      if (!disposed) onMessage(data);
    },
    onError(detail) {
      if (!disposed) emit({ type: 'error', detail });
    },
    onClose(info) {
      if (disposed) return;
      if (live) saveLocks();
      halt();
      // the relay dropped every app of this link: close them in the core
      // as its CONN_CLOSE would (drags, selections and focus end there;
      // each emits 'disconnect' and closes the conn's handles). On a
      // session link the remote core does the same locally (nothing is
      // sent: halt() ended that) while the apps live on in the relay —
      // session() is null for these 'disconnect's, which tells them apart.
      session = null;
      for (const conn of [...conns]) {
        const f = new Uint8Array(5);
        f[0] = FRAME_CONN_CLOSE;
        new DataView(f.buffer).setUint32(1, conn, true);
        const p = toWasm(f, 0, 5);
        if (p) run(ex.wland_on_frame, p, 5);
      }
      conns.clear();
      touchConns.clear();
      closeHandles(() => true);
      ex = real; // (the remote core's mirror goes with it)
      // the next link's compositor starts with an empty clipboard
      if (selection.conn || selection.mimes.length) {
        selection = { conn: 0, mimes: [] };
        emit({ type: 'selection', conn: 0, mimes: [] });
      }
      emit({ type: 'close', takenOver: !!(info && info.takenOver) });
    },
  };

  // what the link's FEATURE frames settled: the clipboard bridge and the
  // external-buffer global (getters: they emit nothing)
  function noteFeatures() {
    if (bridge === null) {
      const s = ex.wland_selection_bridged() >>> 0;
      if (s !== 2) bridge = s === 1;
    }
    if (extBuffers === null) {
      const s = ex.wland_external_buffers() >>> 0;
      if (s !== 2) extBuffers = s === 1;
    }
  }
  // (no engine call: safe while a commit's pixels are being read)
  const bridged = ()                 => (live ? bridge : null);

  // the keymap to the core (the built-in: an empty text)
  function applyKeymap()          {
    let ok = 0;
    const text = keymap ? enc.encode(keymap.text) : new Uint8Array(0);
    const mods = keymap ? new Uint8Array(keymap.mods.buffer, keymap.mods.byteOffset, keymap.mods.byteLength) : new Uint8Array(0);
    run(() => inWasm(text, (tp, tl) => inWasm(mods, (mp, ml) => { ok = ex.wland_set_keymap(tp, tl, mp, ml); })));
    return ok === 1;
  }

  // the closing link's compositor's lock state (keyboardLocks, then any
  // Caps Lock / NumLock presses) is what the next one starts from
  function saveLocks() {
    locks = ex.wland_keyboard_locks_state() & 3; // a getter: emits nothing
  }

  // the link is gone: nothing reaches it from here on, pending promises and
  // unprocessed frames are void
  function halt() {
    live = false;
    pending = null;
    for (const rd of selectionReads.values()) { clearTimeout(rd.timer); rd.resolve(null); }
    selectionReads.clear();
    ownSelection = null;
    dragAct = 0;
    gen++;
    stall = false;
    inbox.length = 0;
    pos = 0;
    // a pending read keeps writing into the staging buffer it was given:
    // the next link's reads get their own
    if (reading.size) stage = new Uint8Array(0);
  }

  const engine         = {
    version,
    stats,
    start() {
      if (!disposed) link.start(callbacks);
    },
    dispose() {
      if (disposed) return;
      disposed = true;
      halt();
      conns.clear();
      closeHandles(() => true);
      queue.length = 0;
      if (typeof link.close === 'function') link.close();
    },

    // output
    setScale(scale, scale120) {
      output.scale = Math.max(1, Math.min(4, Math.round(scale)));
      output.scale120 = Math.max(1, Math.round(scale120));
      if (live) run(ex.wland_set_dpr, output.scale, output.scale120);
    },
    setOutput(width, height) {
      output.width = Math.round(width);
      output.height = Math.round(height);
      if (live) run(ex.wland_desktop_size, output.width, output.height);
    },
    setSuspended(suspended) {
      output.suspended = !!suspended;
      if (live) run(ex.wland_set_suspended, output.suspended ? 1 : 0);
    },
    setBounds(width, height, decoratedWidth = 0, decoratedHeight = 0) {
      const pair = (w        , h        ) => {
        const rw = Math.round(w) || 0, rh = Math.round(h) || 0;
        return rw > 0 && rh > 0 ? [rw, rh] : [0, 0];
      };
      const next = [...pair(width, height), ...pair(decoratedWidth, decoratedHeight)];
      if (next.every((v, i) => v === bounds[i])) return;
      bounds.splice(0, 4, ...next);
      if (live) run(ex.wland_set_bounds, bounds[0], bounds[1], bounds[2], bounds[3]);
    },
    tick(time, refresh) {
      if (!live) return;
      flushMotion(false);
      // presentation is stalled on the buffer source: nothing new is
      // drawn, so feedback and frame callbacks wait (apps render at most
      // one frame ahead of what is shown)
      if (stall) return;
      const display = refresh !== undefined;
      // a display frame began a little before its callback runs: how long
      // ago, so the relay can date presentation to the frame (not after 1 s:
      // then `time` is no rAF timestamp of now)
      const age = display ? performance.now() - time : 0;
      const ageUs = age > 0 && age < 1000 ? Math.round(age * 1000) : 0;
      const refreshNs = display && refresh > 0 && refresh < 1000 ? Math.round(refresh * 1e6) : 0;
      run(ex.wland_tick, time >>> 0, ageUs, refreshNs, display ? 1 : 0);
    },

    // pointer
    pointerMotion(conn, time, x, y, relative) {
      if (!live) return;
      stats.motions++;
      if (pending && pending.conn !== conn) flushMotion(true);
      const dx = relative ? relative.dx || 0 : 0, dy = relative ? relative.dy || 0 : 0;
      const dxu = relative ? relative.dxUnaccel ?? dx : 0, dyu = relative ? relative.dyUnaccel ?? dy : 0;
      const utime = relative && Number.isFinite(relative.time) ? relative.time  : time * 1000;
      if (!pending) pending = { conn, time: 0, x: 0, y: 0, dx: 0, dy: 0, dxu: 0, dyu: 0, utime: 0 };
      pending.time = time >>> 0;
      pending.x = x;
      pending.y = y;
      pending.dx += dx;
      pending.dy += dy;
      pending.dxu += dxu;
      pending.dyu += dyu;
      pending.utime = Math.max(0, Math.round(utime));
    },
    pointerEnter: call((conn, surface, x, y) => ex.wland_pointer_enter(conn, surface, fixed(x), fixed(y)), true),
    pointerLeave: call((conn) => ex.wland_pointer_leave(conn), true),
    pointerButton: call((conn, time, button, pressed) =>
      ex.wland_pointer_button(conn, time >>> 0, button, pressed ? 1 : 0), true),
    pointerAxis: call((conn, time, axis, value, value120) =>
      ex.wland_pointer_axis(conn, time >>> 0, axis, fixed(value), value120), true),
    // touch: in order with the pointer calls (a finger the embedder sends
    // one app as touch and another as the pointer), so pending motion first
    touchDown: call((conn, time, surface, id, x, y) =>
      ex.wland_touch_down(conn, time >>> 0, surface, id | 0, fixed(x), fixed(y)), true),
    touchMotion: call((conn, time, id, x, y) => ex.wland_touch_motion(conn, time >>> 0, id | 0, fixed(x), fixed(y)), true),
    touchUp: call((conn, time, id) => ex.wland_touch_up(conn, time >>> 0, id | 0), true),
    touchFrame: call((conn) => ex.wland_touch_frame(conn), true),
    touchCancel: call((conn) => ex.wland_touch_cancel(conn), true),
    touchBound: (conn) => live && touchConns.has(conn >>> 0),
    pointerLockGranted: call((conn, surface) => ex.wland_pointer_lock_granted(conn, surface), true),
    pointerLockLost: call((conn) => ex.wland_pointer_lock_lost(conn), true),

    // keyboard + text input
    keyboardEnter: call((conn, surface) => ex.wland_keyboard_enter(conn, surface)),
    keyboardLeave: call((conn) => ex.wland_keyboard_leave(conn)),
    key: call((conn, time, code, pressed) => ex.wland_key(conn, time >>> 0, code, pressed ? 1 : 0)),
    keyboardLocks(capsLock, numLock) {
      locks = (capsLock ? 1 : 0) | (numLock ? 2 : 0);
      if (live) run(ex.wland_keyboard_locks, locks);
    },
    setKeymap(text) {
      const next = text == null ? null : checkKeymap(text);
      if (next?.text === keymap?.text) return;
      keymap = next;
      if (live && !applyKeymap()) log('wland_set_keymap refused the keymap');
    },
    keymap() {
      if (keymap) return keymap;
      if (!builtinKeymap) {
        const ptr = real.wland_default_keymap_ptr() >>> 0, len = real.wland_default_keymap_len() >>> 0;
        builtinKeymap = parseKeymap(dec.decode(new Uint8Array(real.memory.buffer, ptr, len)));
      }
      return builtinKeymap;
    },
    textInputPreedit: call((conn, text) => withUtf8(text, (ptr, len) =>
      ex.wland_text_input_preedit(conn, ptr, len, len, len))),
    textInputCommit: call((conn, text) => withUtf8(text, (ptr, len) =>
      ex.wland_text_input_commit_string(conn, ptr, len))),

    // window management
    popupDismiss: call((conn, surface) => ex.wland_popup_dismiss(conn, surface), true),
    requestResize: (conn, surface, width, height) =>
      caused((t) => ex.wland_request_resize(conn, surface, Math.round(width), Math.round(height), t)),
    setMaximized: (conn, surface, on) => caused((t) => ex.wland_set_maximized(conn, surface, on ? 1 : 0, t)),
    setFullscreen: (conn, surface, on) => caused((t) => ex.wland_set_fullscreen(conn, surface, on ? 1 : 0, t)),
    setTiled: (conn, surface, edges, width = 0, height = 0) =>
      caused((t) => ex.wland_set_tiled(conn, surface, edges & 15, Math.round(width) || 0, Math.round(height) || 0, t)),
    // minimizing sends a pointer leave: after any pending motion
    setMinimized: call((conn, surface, on) => ex.wland_set_minimized(conn, surface, on ? 1 : 0), true),
    setVisible: call((conn, surface, on) => ex.wland_set_visible(conn, surface, on ? 1 : 0)),
    setWindowPosition: call((conn, surface, x, y) => ex.wland_set_window_position(conn, surface, Math.round(x) || 0, Math.round(y) || 0)),
    close: call((conn, surface) => ex.wland_close(conn, surface)),
    dragMotion: call((conn, surface, time, x, y) =>
      ex.wland_drag_motion(conn, surface, time >>> 0, fixed(x), fixed(y)), true),
    dragDrop: call((later          ) => ex.wland_drag_drop(later ? 1 : 0), true),
    dragCancel: call(() => ex.wland_drag_cancel(), true),

    // clipboard
    selection: () => ({ conn: selection.conn, mimes: [...selection.mimes] }),
    selectionBridged: () => bridged(),
    externalBuffers: () => (live ? extBuffers : null),
    session: () => (live && session ? { id: session.id } : null),
    setSelection(data) {
      if (!live) return false;
      const b = bridged();
      if (b !== true) {
        if (b === false && !noBridgeLogged) { noBridgeLogged = true; log(`setSelection: ${NO_SELECTION_BRIDGE}; not set`); }
        return false;
      }
      if (data == null) {
        if (selection.conn !== 0 || !ownSelection) return true;
        run(ex.wland_set_selection, 0, 0);
        return true;
      }
      const packed = packEntries(data);
      if (!packed || !packed.bytes.length) return false;
      // in place before the call: its 'selection' event may be answered
      // with a readSelection
      const prev = ownSelection;
      ownSelection = packed.own;
      let ok = 0;
      inWasm(packed.bytes, (ptr, len) => run(() => { ok = ex.wland_set_selection(ptr, len); }));
      if (ok !== 1) ownSelection = prev;
      return ok === 1;
    },
    dragBegin(mimes, actions = DND_COPY) {
      if (!live) return false;
      const b = bridged();
      if (b !== true) {
        if (b === false && !noBridgeLogged) { noBridgeLogged = true; log(`dragBegin: ${NO_SELECTION_BRIDGE}; not begun`); }
        return false;
      }
      if (!mimes.length || mimes.some((m) => !m || m.includes('\0'))) return false;
      let ok = 0;
      inWasm(enc.encode(mimes.join('\0')), (ptr, len) => run(() => { ok = ex.wland_drag_begin(ptr, len, actions & (DND_COPY | DND_MOVE)); }), true);
      return ok === 1;
    },
    dragData(data) {
      if (!live) return false;
      const packed = data == null ? { bytes: EMPTY } : packEntries(data);
      if (!packed) return false;
      let ok = 0;
      inWasm(packed.bytes, (ptr, len) => run(() => { ok = ex.wland_drag_data(ptr, len); }), true);
      return ok === 1;
    },
    dragAction: () => (live ? dragAct : 0),
    readSelection(mime, options) {
      if (!live) return Promise.resolve(null);
      if (bridged() === false) return Promise.reject(new Error(NO_SELECTION_BRIDGE));
      if (selection.conn === 0) {
        const bytes = ownSelection?.get(mime);
        return Promise.resolve(bytes ? bytes.slice() : null);
      }
      const max = Math.max(0, Math.min(0xffffffff, Math.floor(options?.maxBytes ?? 16 * 1024 * 1024)));
      const timeout = options?.timeout ?? 5000;
      const id = nextRead++ >>> 0 || (nextRead = 2, 1);
      return new Promise                   ((resolve) => {
        let asked = 0;
        withUtf8(mime, (ptr, len) => run(() => { asked = ex.wland_read_selection(ptr, len, id, max); }));
        if (!asked) return resolve(null);
        const timer = setTimeout(() => {
          if (selectionReads.delete(id)) resolve(null);
        }, timeout);
        selectionReads.set(id, { resolve, timer });
      });
    },
  };
  return engine;
}

// node:fs/promises in Node (Bun, Deno), else undefined. Through
// process.getBuiltinModule, not import(): a bundler sees no import to
// externalize (and warn about) in a browser build.
function nodeFs()                                                {
  const proc = (globalThis                                                            ).process;
  return proc?.getBuiltinModule?.('node:fs/promises')                                                 ;
}

async function instantiate(src                                    , imports             )                       {
  let exports                     ;
  if (src instanceof WebAssembly.Module) exports = (await WebAssembly.instantiate(src, imports)).exports;
  else if (src instanceof ArrayBuffer || ArrayBuffer.isView(src)) {
    exports = (await WebAssembly.instantiate(src, imports)).instance.exports;
  } else if (String(src).startsWith('file:') && nodeFs()) {
    // Node's fetch can't load file: URLs
    exports = (await WebAssembly.instantiate(await nodeFs() .readFile(new URL(src)), imports)).instance.exports;
  } else exports = (await WebAssembly.instantiateStreaming(fetch(src), imports)).instance.exports;
  return exports                          ;
}

// What to read for a COMMIT, as [start, end, start, end, …] byte offsets
// from pixel (0, 0): each damage rect's span (its first to its last byte —
// the rows in between whole), sorted, merged where spans overlap or lie
// within MERGE_GAP of each other (a page: copying it costs about what another
// call does). An async read()-only source gets one span over everything:
// each of its reads is a round trip (readv() takes all spans in one call
// instead). Bytes outside the spans stay undefined.
const MERGE_GAP = 4096;
function spansOf(damage            , stride        , single         )           {
  const n = damage.length / 4;
  const order           = [];
  for (let i = 0; i < n; i++) order.push(i);
  const start = (i        ) => damage[i * 4 + 1] * stride + damage[i * 4] * 4;
  const end = (i        ) => (damage[i * 4 + 1] + damage[i * 4 + 3] - 1) * stride + (damage[i * 4] + damage[i * 4 + 2]) * 4;
  if (n > 1) order.sort((a, b) => start(a) - start(b));
  const out = [start(order[0]), end(order[0])];
  for (let k = 1; k < n; k++) {
    const s = start(order[k]), e = end(order[k]);
    if (single || s <= out[out.length - 1] + MERGE_GAP) out[out.length - 1] = Math.max(out[out.length - 1], e);
    else out.push(s, e);
  }
  return out;
}

// FEATURE session's bytes: u64 session_id, as 16 hex digits
function sessionId(dv          , off        , len        )         {
  return len >= 17 ? dv.getBigUint64(off + 9, true).toString(16).padStart(16, '0') : '0'.repeat(16);
}

// A link message packs one or more self-delimiting frames (STREAM.md);
// returns the byte length of the frame at `off`, or -1 if unknown/short.
function frameLen(dv          , off        , total        )         {
  const room = total - off;
  const u32 = (at        ) => (at + 4 <= total ? dv.getUint32(at, true) : -1);
  const t = dv.getUint8(off);
  switch (t) {
    case 0x01: return room < 9 ? -1 : 9 + u32(off + 5);                  // WIRE
    case 0x03: case 0x04: return 5;                                      // CONN_OPEN/CLOSE
    case FRAME_BUFFER: {
      if (room < BUFFER_HEADER) return -1;
      const n = u32(off + 17);
      if (room < BUFFER_HEADER + n * 16) return -1;
      let len = BUFFER_HEADER + n * 16;
      for (let i = 0; i < n; i++) {
        const r = off + BUFFER_HEADER + i * 16;
        len += dv.getInt32(r + 8, true) * dv.getInt32(r + 12, true) * 4;
      }
      return len;
    }
    case 0x05: {                                                         // FDMSG
      const bl = u32(off + 9);
      if (bl < 0) return -1;
      const al = u32(off + 13 + bl);
      return al < 0 ? -1 : 13 + bl + 4 + al;
    }
    case 0x06: return 13;                                                // SRVOBJ
    case FRAME_BUFFER_LZ: {
      const n = u32(off + 17);
      if (n < 0) return -1;
      const comp = u32(off + BUFFER_HEADER + n * 16 + 4);
      return comp < 0 ? -1 : BUFFER_HEADER + n * 16 + 8 + comp;          // + raw_len + comp_len + comp
    }
    case FRAME_HANDLE_OPEN: return room < 17 ? -1 : 17 + u32(off + 13);
    case 0x09: case 0x0b: return 9;                                      // HANDLE_CLOSE, ACK
    case 0x0c: return room < 9 ? -1 : 9 + u32(off + 5);                  // FEATURE
    case 0x12: return 9;                                                 // CONN_SCALE
    case FRAME_CALL: case FRAME_EVENT: return room < 7 ? -1 : 7 + u32(off + 3);
    case FRAME_SURFACE: return SURFACE_LEN;
    case FRAME_COMMIT: return room < 25 ? -1 : 25 + u32(off + 21) + u32(off + 13) * 16;
    default: return -1;
  }
}
