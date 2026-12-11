//! Protocolo do socket unix entre as libs substitutas (lado do compositor) e o host no app.
//! Quadro fixo de 32 bytes, little-endian. O AHardwareBuffer viaja como fd em SCM_RIGHTS
//! (via AHardwareBuffer_sendHandleToUnixSocket), nunca dentro do quadro.

pub const MAGIC: u32 = 0x5457_4c31; // "TWL1"
pub const FRAME_LEN: usize = 32;

#[derive(Debug, Clone, PartialEq)]
pub enum Msg {
    /// host -> compositor: tela do Android (largura, altura, mHz, dpi)
    Output { w: u32, h: u32, mhz: u32, dpi: u32 },
    /// compositor -> host: buffer novo registrado (id), chega com o fd anexado
    BufferAdd { id: u32, w: u32, h: u32, stride: u32, format: u32 },
    /// compositor -> host: apresentar o buffer (page flip)
    Present { id: u32, seq: u64 },
    /// host -> compositor: o buffer anterior ja pode ser reutilizado + timestamp do vsync (ns)
    Flipped { id: u32, seq: u64, vsync_ns: u64 },
    /// host -> compositor: toque (acao 0=down 1=up 2=move, x/y em px da tela)
    Touch { slot: u32, action: u32, x: f32, y: f32 },
    /// host -> compositor: ponteiro relativo/absoluto e botoes
    Pointer { x: f32, y: f32, buttons: u32 },
    /// host -> compositor: tecla (evdev keycode, 1=press 0=release)
    Key { code: u32, down: u32 },
    /// host -> compositor: rolagem
    Axis { dx: f32, dy: f32 },
}

#[derive(Debug, PartialEq)]
pub enum ProtoError {
    Short,
    BadMagic,
    UnknownKind(u32),
}

const K_OUTPUT: u32 = 1;
const K_BUFFER_ADD: u32 = 2;
const K_PRESENT: u32 = 3;
const K_FLIPPED: u32 = 4;
const K_TOUCH: u32 = 5;
const K_POINTER: u32 = 6;
const K_KEY: u32 = 7;
const K_AXIS: u32 = 8;

fn put(b: &mut [u8; FRAME_LEN], off: usize, v: u32) {
    b[off..off + 4].copy_from_slice(&v.to_le_bytes());
}
fn put64(b: &mut [u8; FRAME_LEN], off: usize, v: u64) {
    b[off..off + 8].copy_from_slice(&v.to_le_bytes());
}
fn get(b: &[u8], off: usize) -> u32 {
    u32::from_le_bytes(b[off..off + 4].try_into().unwrap())
}
fn get64(b: &[u8], off: usize) -> u64 {
    u64::from_le_bytes(b[off..off + 8].try_into().unwrap())
}
fn getf(b: &[u8], off: usize) -> f32 {
    f32::from_bits(get(b, off))
}

impl Msg {
    pub fn encode(&self) -> [u8; FRAME_LEN] {
        let mut b = [0u8; FRAME_LEN];
        put(&mut b, 0, MAGIC);
        let kind = match *self {
            Msg::Output { w, h, mhz, dpi } => {
                put(&mut b, 8, w); put(&mut b, 12, h); put(&mut b, 16, mhz); put(&mut b, 20, dpi);
                K_OUTPUT
            }
            Msg::BufferAdd { id, w, h, stride, format } => {
                put(&mut b, 8, id); put(&mut b, 12, w); put(&mut b, 16, h);
                put(&mut b, 20, stride); put(&mut b, 24, format);
                K_BUFFER_ADD
            }
            Msg::Present { id, seq } => { put(&mut b, 8, id); put64(&mut b, 16, seq); K_PRESENT }
            Msg::Flipped { id, seq, vsync_ns } => {
                put(&mut b, 8, id); put64(&mut b, 16, seq); put64(&mut b, 24, vsync_ns);
                K_FLIPPED
            }
            Msg::Touch { slot, action, x, y } => {
                put(&mut b, 8, slot); put(&mut b, 12, action);
                put(&mut b, 16, x.to_bits()); put(&mut b, 20, y.to_bits());
                K_TOUCH
            }
            Msg::Pointer { x, y, buttons } => {
                put(&mut b, 8, x.to_bits()); put(&mut b, 12, y.to_bits()); put(&mut b, 16, buttons);
                K_POINTER
            }
            Msg::Key { code, down } => { put(&mut b, 8, code); put(&mut b, 12, down); K_KEY }
            Msg::Axis { dx, dy } => { put(&mut b, 8, dx.to_bits()); put(&mut b, 12, dy.to_bits()); K_AXIS }
        };
        put(&mut b, 4, kind);
        b
    }

    pub fn decode(b: &[u8]) -> Result<Msg, ProtoError> {
        if b.len() < FRAME_LEN {
            return Err(ProtoError::Short);
        }
        if get(b, 0) != MAGIC {
            return Err(ProtoError::BadMagic);
        }
        Ok(match get(b, 4) {
            K_OUTPUT => Msg::Output { w: get(b, 8), h: get(b, 12), mhz: get(b, 16), dpi: get(b, 20) },
            K_BUFFER_ADD => Msg::BufferAdd {
                id: get(b, 8), w: get(b, 12), h: get(b, 16), stride: get(b, 20), format: get(b, 24),
            },
            K_PRESENT => Msg::Present { id: get(b, 8), seq: get64(b, 16) },
            K_FLIPPED => Msg::Flipped { id: get(b, 8), seq: get64(b, 16), vsync_ns: get64(b, 24) },
            K_TOUCH => Msg::Touch { slot: get(b, 8), action: get(b, 12), x: getf(b, 16), y: getf(b, 20) },
            K_POINTER => Msg::Pointer { x: getf(b, 8), y: getf(b, 12), buttons: get(b, 16) },
            K_KEY => Msg::Key { code: get(b, 8), down: get(b, 12) },
            K_AXIS => Msg::Axis { dx: getf(b, 8), dy: getf(b, 12) },
            k => return Err(ProtoError::UnknownKind(k)),
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn rt(m: Msg) {
        assert_eq!(Msg::decode(&m.encode()).unwrap(), m);
    }

    #[test]
    fn roundtrip() {
        rt(Msg::Output { w: 720, h: 1640, mhz: 60000, dpi: 320 });
        rt(Msg::BufferAdd { id: 3, w: 1080, h: 2400, stride: 1088, format: 1 });
        rt(Msg::Present { id: 3, seq: u64::MAX - 1 });
        rt(Msg::Flipped { id: 3, seq: 9, vsync_ns: 123_456_789_012 });
        rt(Msg::Touch { slot: 1, action: 2, x: 10.5, y: -3.25 });
        rt(Msg::Pointer { x: 1.0, y: 2.0, buttons: 5 });
        rt(Msg::Key { code: 30, down: 1 });
        rt(Msg::Axis { dx: 0.0, dy: -15.0 });
    }

    #[test]
    fn errors() {
        assert_eq!(Msg::decode(&[0; 8]), Err(ProtoError::Short));
        assert_eq!(Msg::decode(&[0; FRAME_LEN]), Err(ProtoError::BadMagic));
        let mut b = Msg::Key { code: 1, down: 1 }.encode();
        b[4] = 99;
        assert_eq!(Msg::decode(&b), Err(ProtoError::UnknownKind(99)));
    }
}
