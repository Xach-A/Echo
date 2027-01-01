"""Builds the test data for the realistic Girl Voice (tests/data/chatterbox):
what the published Chatterbox program makes of a tiny voice model with made-up
weights, so Echo's tests can check its own graphs exactly.

The weights and inputs are not stored: both sides work them out from their
names (made() here, tests/TinyChatterbox.h there). model.txt lists the tensors
("name|shape|centre|size"), expected.safetensors what comes out.

Needs PyTorch, librosa, einops and Chatterbox's source (Resemble AI, MIT):
    python tools/make_chatterbox_test_data.py <folder with .../src/chatterbox>
The libraries it uses beside those (diffusers, torchaudio, s3tokenizer, ...)
are not needed: small stand-ins for the parts that matter are below.
"""
import json
import math
import os
import struct
import sys
import types

import numpy as np
import torch
import torch.nn as nn
import torch.nn.functional as F

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tests", "data", "chatterbox")
SOURCE = os.path.join(os.path.abspath(sys.argv[1]), "src", "chatterbox")
torch.set_num_threads(4)


# ------------------------------------------------------------- numbers from a name
def made(name, count):
    """`count` even random numbers from -1 to 1 that belong to this name (float32, exact)."""
    h = 0xCBF29CE484222325
    for c in name.encode():
        h = (h ^ c) * 0x100000001B3 % 2**64
    with np.errstate(over="ignore"):
        z = np.uint64(h) + np.arange(1, count + 1, dtype=np.uint64) * np.uint64(0x9E3779B97F4A7C15)
        z = (z ^ (z >> np.uint64(30))) * np.uint64(0xBF58476D1CE4E5B9)
        z = (z ^ (z >> np.uint64(27))) * np.uint64(0x94D049BB133111EB)
        z ^= z >> np.uint64(31)
    return ((z >> np.uint64(40)).astype(np.float64) / 2**23 - 1).astype(np.float32)


def tensor(name, *shape):
    return torch.from_numpy(made(name, int(np.prod(shape))).reshape(shape))


# ------------------------------------------- stand-ins for libraries of the program
def module(name, **what):
    parts = name.split(".")
    for i in range(1, len(parts) + 1):
        n = ".".join(parts[:i])
        if n not in sys.modules:
            m = types.ModuleType(n)
            m.__path__ = []
            sys.modules[n] = m
            if i > 1:
                setattr(sys.modules[".".join(parts[: i - 1])], parts[i - 1], m)
    for k, v in what.items():
        setattr(sys.modules[name], k, v)


class Unused(nn.Module):
    pass


class Linear(nn.Linear):
    pass


class GELU(nn.Module):
    def __init__(self, dim_in, dim_out, approximate="none", bias=True):
        super().__init__()
        self.proj = nn.Linear(dim_in, dim_out, bias=bias)

    def forward(self, x):
        return F.gelu(self.proj(x))


class Attention(nn.Module):
    def __init__(self, query_dim, heads, dim_head, dropout=0.0, bias=False, cross_attention_dim=None, upcast_attention=False):
        super().__init__()
        self.heads = heads
        self.to_q, self.to_k, self.to_v = (nn.Linear(query_dim, heads * dim_head, bias=bias) for _ in range(3))
        self.to_out = nn.ModuleList([nn.Linear(heads * dim_head, query_dim), nn.Dropout(dropout)])

    def forward(self, x, encoder_hidden_states=None, attention_mask=None):
        b, t, _ = x.shape
        q, k, v = (f(x).view(b, t, self.heads, -1).transpose(1, 2) for f in (self.to_q, self.to_k, self.to_v))
        if attention_mask is not None:
            attention_mask = attention_mask.view(b, 1, -1, attention_mask.shape[-1])
        return self.to_out[0](F.scaled_dot_product_attention(q, k, v, attn_mask=attention_mask).transpose(1, 2).reshape(b, t, -1))


def turned(q, cos, sin):  # rotary positions: a head's first half and its second
    a, b = q.chunk(2, -1)
    return torch.cat([a * cos - b * sin, a * sin + b * cos], -1)


class MemoryAttention(nn.Module):
    def __init__(self, n, heads):
        super().__init__()
        self.heads = heads
        self.query, self.value, self.out = nn.Linear(n, n), nn.Linear(n, n), nn.Linear(n, n)
        self.key = nn.Linear(n, n, bias=False)
        self.fsmn_block = nn.Conv1d(n, n, 31, groups=n, bias=False)

    def forward(self, x, cos, sin):
        b, t, n = x.shape
        q, k, v = (f(x).view(b, t, self.heads, -1) for f in (self.query, self.key, self.value))
        said = v.reshape(b, t, n)
        memory = self.fsmn_block(F.pad(said.transpose(1, 2), (15, 15))).transpose(1, 2) + said
        q, k, v = (z.transpose(1, 2) for z in (q, k, v))
        x = F.scaled_dot_product_attention(turned(q, cos, sin), turned(k, cos, sin), v)
        return self.out(x.transpose(1, 2).reshape(b, t, n)) + memory


class TokenBlock(nn.Module):
    def __init__(self, n, heads):
        super().__init__()
        self.attn = MemoryAttention(n, heads)
        self.attn_ln = nn.LayerNorm(n, eps=1e-6)
        self.mlp = nn.Sequential(nn.Linear(n, 4 * n), nn.GELU(), nn.Linear(4 * n, n))
        self.mlp_ln = nn.LayerNorm(n)

    def forward(self, x, cos, sin):
        x = x + self.attn(self.attn_ln(x), cos, sin)
        return x + self.mlp(self.mlp_ln(x))


class ModelConfig:  # tiny
    n_mels, n_audio_state, n_audio_head, n_audio_layer, digits = 128, 64, 1, 2, 3


class S3TokenizerV2(nn.Module):
    def __init__(self, name, config=ModelConfig):
        super().__init__()
        n = config.n_audio_state
        self.encoder = nn.Module()
        self.encoder.conv1 = nn.Conv1d(config.n_mels, n, 3, 2, 1)
        self.encoder.conv2 = nn.Conv1d(n, n, 3, 2, 1)
        self.encoder.blocks = nn.ModuleList(TokenBlock(n, config.n_audio_head) for _ in range(config.n_audio_layer))
        self.quantizer = nn.Module()
        self.quantizer._codebook = nn.Module()
        self.quantizer._codebook.project_down = nn.Linear(n, config.digits)
        self.head, self.digits = n // config.n_audio_head, config.digits

    @property
    def device(self):
        return self.encoder.conv1.weight.device

    def quantize(self, mel, lengths=None):
        x = F.gelu(self.encoder.conv2(F.gelu(self.encoder.conv1(mel)))).transpose(1, 2)
        a = torch.arange(x.shape[1]).float()[:, None] / 10000 ** (torch.arange(0, self.head, 2).float() / self.head)
        for block in self.encoder.blocks:
            x = block(x, a.cos(), a.sin())
        h = (torch.tanh(self.quantizer._codebook.project_down(x)) * 0.9990000128746033).round() + 1
        return (h * 3 ** torch.arange(self.digits).float()).sum(-1).long()


module("diffusers.models.attention", GEGLU=Unused, GELU=GELU, AdaLayerNorm=Unused, AdaLayerNormZero=Unused, ApproximateGELU=Unused)
module("diffusers.models.attention_processor", Attention=Attention)
module("diffusers.models.lora", LoRACompatibleLinear=Linear)
module("diffusers.models.activations", get_activation=lambda n: {"silu": nn.SiLU, "mish": nn.Mish, "gelu": nn.GELU, "relu": nn.ReLU}[n]())
module("diffusers.utils.torch_utils", maybe_allow_in_graph=lambda c: c)
module("conformer", ConformerBlock=Unused)
module("omegaconf", DictConfig=dict)
module("torchaudio", functional=None)
module("torchaudio.transforms", Resample=Unused)
module("torchaudio.compliance.kaldi", fbank=None)
module("s3tokenizer.utils", padding=None)
module("s3tokenizer.model_v2", S3TokenizerV2=S3TokenizerV2, ModelConfig=ModelConfig)

# The program's own files, as a package of their own.
module("cb.models")
sys.modules["cb"].__path__ = [SOURCE]
sys.modules["cb.models"].__path__ = [os.path.join(SOURCE, "models")]
from cb.models.s3gen import decoder as decoder_file  # noqa: E402
from cb.models.s3gen.decoder import ConditionalDecoder  # noqa: E402
from cb.models.s3gen.flow import CausalMaskedDiffWithXvec  # noqa: E402
from cb.models.s3gen.hifigan import HiFTGenerator  # noqa: E402
from cb.models.s3gen.transformer.upsample_encoder import PreLookaheadLayer, Upsample1D, UpsampleConformerEncoder  # noqa: E402
from cb.models.s3tokenizer.s3tokenizer import S3Tokenizer  # noqa: E402

# --------------------------------------------------------------------- the model
PRINT = 16
encoder = UpsampleConformerEncoder(
    output_size=64, attention_heads=1, linear_units=96, num_blocks=2, dropout_rate=0.0, positional_dropout_rate=0.0,
    attention_dropout_rate=0.0, normalize_before=True, input_layer="linear", pos_enc_layer_type="rel_pos_espnet",
    selfattention_layer_type="rel_selfattn", input_size=64, use_cnn_module=False, macaron_style=False)
encoder.up_encoders = encoder.up_encoders[:1]
encoder.pre_lookahead_layer = PreLookaheadLayer(channels=64, pre_lookahead_len=3)  # (512 wide whatever it is told)
encoder.up_layer = Upsample1D(channels=64, out_channels=64, stride=2)


def flow_net(meanflow):
    return ConditionalDecoder(in_channels=320, out_channels=80, causal=True, channels=[64], dropout=0.0, attention_head_dim=64,
                              n_blocks=1, num_mid_blocks=2, num_heads=1, act_fn="gelu", meanflow=meanflow)


class Decoder(nn.Module):
    def __init__(self):
        super().__init__()
        self.estimator = flow_net(True)


net = nn.Module()
net.tokenizer = S3Tokenizer()
net.flow = CausalMaskedDiffWithXvec(input_size=64, spk_embed_dim=PRINT, vocab_size=3**ModelConfig.digits, encoder=encoder, decoder=Decoder())
net.mel2wav = HiFTGenerator(sampling_rate=24000, base_channels=32, upsample_rates=[8, 5, 3], upsample_kernel_sizes=[16, 11, 7],
                            source_resblock_kernel_sizes=[7, 7, 11], source_resblock_dilation_sizes=[[1, 3, 5]] * 3,
                            f0_predictor=lambda mel: torch.zeros(1, mel.shape[2]))  # (the real one's stays below the threshold)
net.eval()

lines, values = [], {}
for name, p in net.named_parameters():
    shape = tuple(p.shape)
    centre = 0.0
    if len(shape) == 1:
        size = 0.25 if name.endswith(".bias") else 0.5
        centre = 0.0 if name.endswith(".bias") else 1.0  # layer norms, the snakes' alpha
    elif name.endswith("original0"):  # weight norm: how long each row is
        size, centre = 0.25, 1.0
    elif name.endswith("time_embed_mixer.weight"):
        size = 0.125
    else:
        size = 2.0 ** round(math.log2(1.7 / math.sqrt(np.prod(shape[1:]))))
    if name == "flow.input_embedding.weight" or name.endswith("project_down.weight"):
        size = 1.0
    values[name] = (tensor(name, *shape) * size + centre).reshape(shape)
    lines.append("%s|%s|%g|%g" % (name, " ".join(map(str, shape)), centre, size))
state = net.state_dict()
for name, v in values.items():
    state[name] = v
net.load_state_dict(state)
normal = flow_net(False).eval()  # the same without the part only the distilled model has
normal.load_state_dict({k: v for k, v in net.flow.decoder.estimator.state_dict().items() if "time_embed_mixer" not in k})
os.makedirs(OUT, exist_ok=True)
with open(os.path.join(OUT, "model.txt"), "w", newline="\n") as f:
    f.write("\n".join(lines) + "\n")

# ---------------------------------------------------------------- what it makes
expected = {}
with torch.inference_mode():
    # What the tokenizer hears: 30 tokens (1.2 s) of a sound that changes.
    n = 30 * 640
    t = np.arange(n) / 16000
    audio = (0.2 * np.sin(2 * np.pi * (150 * t + 60 * t * t)) * (1 + np.sin(2 * np.pi * 3 * t))).astype(np.float32) + 0.02 * made("audio", n)
    mel = net.tokenizer.log_mel_spectrogram(torch.from_numpy(audio)[None])
    expected["heard"] = mel[0]
    tokens = net.tokenizer.quantize(mel)
    expected["tokens"] = tokens[0].float()
    print("tokens:", tokens[0].tolist())

    # The outline of 20 tokens.
    given = (made("given tokens", 20) * 13.5 + 13.5).astype(np.int64)[None]
    x = net.flow.input_embedding(torch.from_numpy(given))
    h, _ = net.flow.encoder(x, torch.tensor([20]))
    outline = net.flow.encoder_proj(h).transpose(1, 2)
    expected["outline"] = outline[0]

    voice = net.flow.spk_embed_affine_layer(F.normalize(tensor("print", 1, PRINT), dim=1))
    expected["voice"] = voice[0]

    # A step of the flow for the same 20 tokens, a third of the way.
    noise, known = tensor("noise", 1, 80, 40) * 2, tensor("known", 1, 80, 40)
    known[:, :, 32:] = 0
    mask, at, to, guidance = torch.ones(1, 1, 40), torch.tensor([0.3]), torch.tensor([0.8]), 0.4

    def way():
        told = normal(noise, mask, outline, at, spks=voice, cond=known)
        untold = normal(noise, mask, 0 * outline, at, spks=0 * voice, cond=0 * known)
        return (told + guidance * (told - untold))[0]

    expected["way"] = way()
    expected["way.distilled"] = net.flow.decoder.estimator(noise, mask, outline, at, spks=voice, cond=known, r=to)[0]
    e = normal
    expected["time"] = F.mish(e.time_mlp(e.time_embeddings(at)))[0]
    # The same when the first 12 tokens are an example that doesn't attend to
    # what comes after it (how Echo saves working through it every time).
    parts = [0] * 24 + [1] * 16
    allowed = torch.tensor([[parts[b] <= parts[a] for b in range(40)] for a in range(40)])[None]
    whole = decoder_file.add_optional_chunk_mask
    decoder_file.add_optional_chunk_mask = lambda x, mask, *rest: allowed
    expected["way.kept"] = way()
    decoder_file.add_optional_chunk_mask = whole
    assert (expected["way.kept"][:, :24] - expected["way"][:, :24]).abs().max() > 1e-3

    # 8 frames of sound.
    source = tensor("source", 1, 9, 8 * 480)
    random = torch.randn_like
    torch.randn_like = lambda x: source if x.shape == source.shape else torch.zeros_like(x)
    sound, _ = net.mel2wav.inference(tensor("mel", 1, 80, 8) * 2 - 3)
    torch.randn_like = random
    expected["sound"] = sound.reshape(-1)
    print("sound: rms %.3g, largest %.3g" % (sound.pow(2).mean().sqrt(), sound.abs().max()))

head, blob = {}, b""
for name, v in expected.items():
    b = v.numpy().astype("<f4").tobytes()
    head[name] = {"dtype": "F32", "shape": list(v.shape), "data_offsets": [len(blob), len(blob) + len(b)]}
    blob += b
    print("%-14s %-12s rms %.3g" % (name, "x".join(map(str, v.shape)), v.float().pow(2).mean().sqrt()))
text = json.dumps(head).encode()
text += b" " * (-len(text) % 8)
with open(os.path.join(OUT, "expected.safetensors"), "wb") as f:
    f.write(struct.pack("<Q", len(text)) + text + blob)
print("%d tensors, %.2f million numbers; %.0f kB expected" % (len(lines), sum(v.numel() for v in values.values()) / 1e6, len(blob) / 1e3))
