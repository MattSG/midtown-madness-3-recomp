//! mm3_link: carries the game's network tunnel to friends with a code instead
//! of an address, so nobody forwards a port. iroh connects the two PCs directly
//! through their routers where it can and over a public relay where it cannot,
//! end-to-end encrypted either way.
//!
//!   mm3_link host CODE PORT   friends' packets go to the game's relay
//!                             (net_relay.c) on 127.0.0.1:PORT
//!   mm3_link join CODE PORT   the game's peer is 127.0.0.1:PORT
//!
//! The host's key is made from the code, so the code alone finds the host and
//! only someone who has it can. With --child it stops when stdin closes, which
//! is when the game that started it ends, however it ends.
use bytes::Bytes;
use iroh::endpoint::{Connection, presets};
use iroh::{Endpoint, SecretKey};
use sha2::{Digest, Sha256};
use std::{io::Read, net::SocketAddr, sync::Arc, time::Duration};
use tokio::{net::UdpSocket, sync::Semaphore, time::sleep};

const ALPN: &[u8] = b"mm3-link/1";
const FRIENDS: usize = 63; // a room of 64 (mm3_live_state.h), less the host
const TUNNEL_MAX: usize = 1540; // net_relay.c RELAY_DATAGRAM
const HEAD: usize = 3;
type Error = Box<dyn std::error::Error + Send + Sync>;

/// Case, dashes and spaces do not matter. Short codes could be guessed.
fn host_key(code: &str) -> Result<SecretKey, Error> {
    let code: String = code.chars().filter(char::is_ascii_alphanumeric).collect::<String>().to_uppercase();
    if code.len() < 12 {
        return Err("the code needs at least 12 letters and digits".into());
    }
    Ok(SecretKey::from_bytes(&Sha256::digest(format!("mm3-link host key {code}")).into()))
}

/// A tunnel packet can exceed what one internet packet carries, so it goes in
/// up to 15 pieces: [seq hi, seq lo, index << 4 | count, data].
fn split(seq: u16, packet: &[u8], room: usize) -> impl Iterator<Item = Bytes> + '_ {
    let size = room.saturating_sub(HEAD).max(packet.len().div_ceil(15)).max(1);
    let count = packet.len().div_ceil(size) as u8;
    packet.chunks(size).enumerate().map(move |(i, data)| {
        let mut b = Vec::with_capacity(HEAD + data.len());
        b.extend_from_slice(&seq.to_be_bytes());
        b.push((i as u8) << 4 | count);
        b.extend_from_slice(data);
        b.into()
    })
}

#[derive(Default)]
struct Joiner {
    slots: [(u16, Vec<Option<Bytes>>); 16],
}
impl Joiner {
    /// The whole packet once its last missing piece arrives.
    fn add(&mut self, b: Bytes) -> Option<Vec<u8>> {
        if b.len() <= HEAD {
            return None;
        }
        let seq = u16::from_be_bytes([b[0], b[1]]);
        let (index, count) = ((b[2] >> 4) as usize, (b[2] & 15) as usize);
        if index >= count {
            return None;
        }
        let slot = &mut self.slots[seq as usize % 16];
        if slot.0 != seq || slot.1.len() != count {
            *slot = (seq, vec![None; count]);
        }
        slot.1[index] = Some(b.slice(HEAD..));
        if slot.1.iter().any(Option::is_none) {
            return None;
        }
        let whole: Vec<u8> = std::mem::take(&mut slot.1).into_iter().flatten().flatten().collect();
        (whole.len() <= TUNNEL_MAX).then_some(whole)
    }
}

/// Whether packets go straight to the friend or through the public relay.
async fn report_path(conn: Connection) {
    let mut last = None;
    loop {
        let now = conn.paths().iter().find(|p| p.is_selected()).map(|p| (p.is_relay(), p.rtt().as_millis()));
        if let Some((relay, ms)) = now
            && last != Some(relay)
        {
            eprintln!("  LINK: {} connection, {ms} ms", if relay { "relayed" } else { "direct" });
            last = Some(relay);
        }
        sleep(Duration::from_secs(2)).await;
    }
}

/// Both ways between the connection and the game until the connection ends.
/// The game's address is fixed (host) or whoever last spoke to us (join).
async fn pump(conn: &Connection, game: &UdpSocket, mut peer: Option<SocketAddr>) -> Result<(), Error> {
    let (mut joiner, mut seq, mut buf) = (Joiner::default(), 0u16, [0u8; 2048]);
    let fixed = peer.is_some();
    let watch = report_path(conn.clone());
    tokio::pin!(watch);
    loop {
        tokio::select! {
            got = conn.read_datagram() => {
                if let (Some(packet), Some(to)) = (joiner.add(got?), peer) {
                    let _ = game.send_to(&packet, to).await;
                }
            }
            got = game.recv_from(&mut buf) => {
                // Windows reports a closed local port here; the game may come back.
                let Ok((n, from)) = got else { sleep(Duration::from_millis(50)).await; continue };
                if fixed && peer != Some(from) || n > TUNNEL_MAX { continue }
                peer = Some(from);
                seq = seq.wrapping_add(1);
                for piece in split(seq, &buf[..n], conn.max_datagram_size().unwrap_or(1100)) {
                    let _ = conn.send_datagram(piece); // lost like any packet
                }
            }
            _ = &mut watch => {}
        }
    }
}

async fn endpoint(key: SecretKey) -> Result<Endpoint, Error> {
    let mut b = Endpoint::builder(presets::N0).secret_key(key).alpns(vec![ALPN.to_vec()]);
    if std::env::var_os("MM3_LINK_RELAY_ONLY").is_some() {
        b = b.clear_ip_transports(); // for testing: as if no direct path existed
    }
    Ok(b.bind().await?)
}

async fn host(ep: Endpoint, port: u16) -> Result<(), Error> {
    let seats = Arc::new(Semaphore::new(FRIENDS));
    while let Some(incoming) = ep.accept().await {
        let Ok(seat) = seats.clone().try_acquire_owned() else {
            incoming.refuse();
            continue;
        };
        tokio::spawn(async move {
            let _seat = seat;
            let Ok(conn) = incoming.await else { return };
            eprintln!("  LINK: a friend connected");
            // One local socket each: the relay tells players apart by address.
            if let Ok(game) = UdpSocket::bind("127.0.0.1:0").await {
                let _ = pump(&conn, &game, Some(([127, 0, 0, 1], port).into())).await;
            }
            eprintln!("  LINK: a friend left");
        });
    }
    Ok(())
}

async fn join(ep: Endpoint, host: iroh::EndpointId, port: u16) -> Result<(), Error> {
    let game = UdpSocket::bind(("127.0.0.1", port)).await?;
    let mut quiet = false;
    loop {
        match ep.connect(host, ALPN).await {
            Ok(conn) => {
                eprintln!("  LINK: connected to the host");
                quiet = false;
                let _ = pump(&conn, &game, None).await;
                eprintln!("  LINK: lost the host, trying again");
            }
            Err(e) if !quiet => {
                eprintln!("  LINK: no host with this code yet, still trying ({e})");
                quiet = true;
            }
            Err(_) => {}
        }
        sleep(Duration::from_secs(2)).await;
    }
}

async fn run(args: &[String]) -> Result<(), Error> {
    let usage = "usage: mm3_link host|join CODE PORT [--child]";
    let [mode, code, port, ..] = args else { return Err(usage.into()) };
    let (key, port) = (host_key(code)?, port.parse::<u16>()?);
    match mode.as_str() {
        "host" => {
            let ep = endpoint(key).await?;
            ep.online().await;
            eprintln!("  LINK: hosting, friends can join with the code");
            host(ep, port).await
        }
        "join" => join(endpoint(SecretKey::generate()).await?, key.public(), port).await,
        _ => Err(usage.into()),
    }
}

#[tokio::main(worker_threads = 2)]
async fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    if args.iter().any(|a| a == "--child") {
        std::thread::spawn(|| {
            let _ = std::io::stdin().read_to_end(&mut Vec::new());
            std::process::exit(0);
        });
    }
    if let Err(e) = run(&args).await {
        eprintln!("  LINK: {e}");
        std::process::exit(1);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn codes() {
        let a = host_key("ABCD-EFGH-JKLM").unwrap().public();
        assert_eq!(a, host_key(" abcd efgh jklm ").unwrap().public());
        assert_ne!(a, host_key("ABCD-EFGH-JKLN").unwrap().public());
        assert!(host_key("short").is_err());
    }

    #[test]
    fn pieces() {
        for n in [4usize, 1097, 1098, 1540] {
            let packet: Vec<u8> = (0..n).map(|i| i as u8).collect();
            let mut j = Joiner::default();
            let mut p: Vec<_> = split(7, &packet, 1100).collect();
            assert!(p.iter().all(|b| b.len() <= 1100));
            p.reverse(); // out of order
            let got: Vec<_> = p.into_iter().filter_map(|b| j.add(b)).collect();
            assert_eq!(got, [packet]);
        }
        let mut j = Joiner::default();
        for bad in [&[][..], &[0, 1], &[0, 1, 0x00, 9], &[0, 1, 0x32, 9]] {
            assert!(j.add(Bytes::copy_from_slice(bad)).is_none());
        }
        // A lost piece does not leak into the next packet in its slot.
        let old: Vec<_> = split(1, &[1; 1540], 1100).collect();
        let new: Vec<_> = split(17, &[2; 1540], 1100).collect();
        assert!(j.add(old[0].clone()).is_none());
        assert!(j.add(new[1].clone()).is_none());
        assert_eq!(j.add(new[0].clone()).unwrap(), [2; 1540]);
    }
}
