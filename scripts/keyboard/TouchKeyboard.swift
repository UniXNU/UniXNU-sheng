// SPDX-License-Identifier: BSD-2-Clause-Patent
// Native Gboard-grade floating touch keyboard for macOS on Xiaomi Pad 6S Pro (sheng).
// Zero-TCC kernel HID typing (ShengVkbdDevice) + Unicode paste bridge, Bangla Phonetic (Avro)
// & Direct Bangla layouts, language switch key, live text suggestion bar, Emoji picker,
// Clipboard manager, Text Editing pad, Spacebar glide cursor, One-Handed mode, fixed offline
// Writing Tools (NSSpellChecker + tone rewriter + live preview drawer), and QSH Auto-Rotate.

import AppKit
import ApplicationServices
import Darwin
import Foundation
import IOKit
import IOKit.hid
import ObjectiveC
import QuartzCore

// MARK: - Language & Panel Mode Models

private enum KeyboardLanguage: String, CaseIterable {
    case english = "en"
    case banglaPhonetic = "bn_phonetic"
    case banglaDirect = "bn_direct"

    var shortCode: String {
        switch self {
        case .english: return "EN"
        case .banglaPhonetic: return "বাং"
        case .banglaDirect: return "কখ"
        }
    }

    var spacebarLabel: String {
        switch self {
        case .english: return "English"
        case .banglaPhonetic: return "বাংলা ফনেটিক"
        case .banglaDirect: return "বাংলা"
        }
    }

    var menuTitle: String {
        switch self {
        case .english: return "English (QWERTY)"
        case .banglaPhonetic: return "বাংলা (Phonetic / Avro)"
        case .banglaDirect: return "বাংলা (Direct Keyboard)"
        }
    }

    var quickToggleNext: KeyboardLanguage {
        switch self {
        case .english: return .banglaPhonetic
        case .banglaPhonetic: return .english
        case .banglaDirect: return .english
        }
    }

    var cycleAllNext: KeyboardLanguage {
        switch self {
        case .english: return .banglaPhonetic
        case .banglaPhonetic: return .banglaDirect
        case .banglaDirect: return .english
        }
    }
}

private enum KeyboardDrawerMode {
    case keys
    case emoji
    case clipboard
    case textEdit
    case writingTools
}

private enum OneHandedMode: Int {
    case full = 0
    case right = 1
    case left = 2

    var next: OneHandedMode {
        OneHandedMode(rawValue: (rawValue + 1) % 3) ?? .full
    }

    var label: String {
        switch self {
        case .full: return "Full Width"
        case .right: return "One-Handed (Right)"
        case .left: return "One-Handed (Left)"
        }
    }
}

// MARK: - Key Model

private enum KeyAction: Sendable {
    case char(lower: String, upper: String, keyCode: CGKeyCode? = nil, alt: String? = nil)
    case special(title: String, keyCode: CGKeyCode, repeatable: Bool = false, accent: Bool = false)
    case space
    case backspace
    case shift
    case switchPage(Int)
    case languageSwitch
    case commandToggle
    case dismiss
}

private struct KeySpec: Sendable {
    let action: KeyAction
    let weight: CGFloat
    let isFunction: Bool

    init(_ action: KeyAction, weight: CGFloat = 1.0, isFunction: Bool = false) {
        self.action = action
        self.weight = weight
        self.isFunction = isFunction
    }
}

private enum ShiftMode {
    case off
    case once
    case capsLock
}

// MARK: - Bangla Phonetic Engine (Avro / Gboard Rules + High-Frequency Dictionary)

private enum BanglaPhoneticEngine {
    static let bengaliDigits: [Character: String] = [
        "0": "০", "1": "১", "2": "২", "3": "৩", "4": "৪",
        "5": "৫", "6": "৬", "7": "৭", "8": "৮", "9": "৯",
    ]

    // Curated high-frequency Bangladeshi & standard Bangla phonetic dictionary
    private static let dictionary: [String: [String]] = [
        "ami": ["আমি", "আমি"],
        "amra": ["আমরা"],
        "amar": ["আমার"],
        "amake": ["আমাকে"],
        "amader": ["আমাদের"],
        "tumi": ["তুমি"],
        "tomra": ["তোমরা"],
        "tomar": ["তোমার"],
        "tomake": ["তোমাকে"],
        "tomader": ["তোমাদের"],
        "apni": ["আপনি"],
        "apnara": ["আপনারা"],
        "apnar": ["আপনার"],
        "apnake": ["আপনাকে"],
        "apnader": ["আপনাদের"],
        "se": ["সে", "শে"],
        "she": ["সে", "শে"],
        "tini": ["তিনি"],
        "tara": ["তারা"],
        "tader": ["তাদের"],
        "ora": ["ওরা"],
        "oder": ["ওদের"],
        "eta": ["এটা"],
        "ota": ["ওটা"],
        "sheta": ["সেটা"],
        "seta": ["সেটা"],
        "ei": ["এই"],
        "oi": ["ওই", "ঐ"],
        "ki": ["কি", "কী"],
        "kee": ["কী", "কি"],
        "ke": ["কে"],
        "kake": ["কাকে"],
        "kar": ["কার"],
        "keno": ["কেন", "কেনো"],
        "kemon": ["কেমন"],
        "kothay": ["কোথায়", "কোথায়"],
        "kothai": ["কোথায়", "কোথায়"],
        "kokhon": ["কখন"],
        "kivabe": ["কীভাবে", "কিভাবে"],
        "kibhabe": ["কীভাবে", "কিভাবে"],
        "koto": ["কত", "কতো"],
        "konta": ["কোনটা"],
        "kono": ["কোনো", "কোন"],
        "kisu": ["কিছু"],
        "kichu": ["কিছু"],
        "keu": ["কেউ"],
        "acho": ["আছো", "আছ"],
        "aso": ["আছো", "আসো"],
        "achen": ["আছেন"],
        "asen": ["আছেন", "আসেন"],
        "achi": ["আছি"],
        "asi": ["আছি", "আসি"],
        "ache": ["আছে"],
        "ase": ["আছে", "আসে"],
        "nai": ["নাই", "নেই"],
        "nei": ["নেই", "নাই"],
        "na": ["না"],
        "ha": ["হ্যাঁ", "হা"],
        "haa": ["হ্যাঁ", "হাঁ"],
        "hya": ["হ্যাঁ"],
        "ji": ["জি", "জী"],
        "jee": ["জী", "জি"],
        "valo": ["ভালো", "ভাল"],
        "bhalo": ["ভালো", "ভাল"],
        "valobashi": ["ভালোবাসি"],
        "bhalobashi": ["ভালোবাসি"],
        "valobasha": ["ভালোবাসা"],
        "bhalobasha": ["ভালোবাসা"],
        "khub": ["খুব"],
        "onek": ["অনেক"],
        "beshi": ["বেশি"],
        "kom": ["কম"],
        "sob": ["সব"],
        "shob": ["সব"],
        "sobai": ["সবাই"],
        "shobai": ["সবাই"],
        "sobar": ["সবার"],
        "shobar": ["সবার"],
        "dhonnobad": ["ধন্যবাদ"],
        "dhonnyobad": ["ধন্যবাদ"],
        "shagotom": ["স্বাগতম"],
        "shuvo": ["শুভ"],
        "shubho": ["শুভ"],
        "shokal": ["সকাল"],
        "sokal": ["সকাল"],
        "dupur": ["দুপুর"],
        "bikal": ["বিকেল", "বিকাল"],
        "bikel": ["বিকেল"],
        "shondha": ["সন্ধ্যা"],
        "sondha": ["সন্ধ্যা"],
        "rat": ["রাত"],
        "ratri": ["রাত্রি"],
        "din": ["দিন"],
        "aj": ["আজ"],
        "aaj": ["আজ"],
        "ajke": ["আজকে"],
        "kal": ["কাল"],
        "kalke": ["কালকে"],
        "porshu": ["পরশু"],
        "ekhon": ["এখন"],
        "tokhon": ["তখন"],
        "jokhon": ["যখন"],
        "ekhane": ["এখানে"],
        "okhane": ["ওখানে"],
        "shekhane": ["সেখানে"],
        "bangla": ["বাংলা"],
        "bangladesh": ["বাংলাদেশ"],
        "dhaka": ["ঢাকা"],
        "chattogram": ["চট্টগ্রাম"],
        "chittagong": ["চট্টগ্রাম"],
        "sylhet": ["সিলেট"],
        "rajshahi": ["রাজশাহী"],
        "khulna": ["খুলনা"],
        "barishal": ["বরিশাল"],
        "rangpur": ["রংপুর"],
        "mymensingh": ["ময়মনসিংহ"],
        "desh": ["দেশ"],
        "shonar": ["সোনার"],
        "sonar": ["সোনার"],
        "bhasha": ["ভাষা"],
        "vasa": ["ভাষা"],
        "assalamu": ["আসসালামু"],
        "salam": ["সালাম"],
        "alaikum": ["আলাইকুম"],
        "walaikum": ["ওয়ালাইকুম"],
        "inshallah": ["ইনশাআল্লাহ"],
        "alhamdulillah": ["আলহামদুলিল্লাহ"],
        "mashallah": ["মাশাআল্লাহ"],
        "subhanallah": ["সুবহানাল্লাহ"],
        "allah": ["আল্লাহ"],
        "eid": ["ঈদ"],
        "mubarak": ["মোবারক"],
        "jonmodin": ["জন্মদিন"],
        "khobor": ["খবর"],
        "kotha": ["কথা"],
        "kaj": ["কাজ"],
        "manush": ["মানুষ"],
        "shomoy": ["সময়", "সময়"],
        "somoy": ["সময়", "সময়"],
        "jibon": ["জীবন"],
        "mon": ["মন"],
        "thik": ["ঠিক"],
        "bhul": ["ভুল"],
        "vul": ["ভুল"],
        "shotto": ["সত্য"],
        "mithya": ["মিথ্যা"],
        "shundor": ["সুন্দর"],
        "sundor": ["সুন্দর"],
        "kharap": ["খারাপ"],
        "boro": ["বড়", "বড়"],
        "choto": ["ছোট"],
        "notun": ["নতুন"],
        "purono": ["পুরোনো", "পুরনো"],
        "ekdom": ["একদম"],
        "ekta": ["একটা"],
        "ekti": ["একটি"],
        "duita": ["দুইটা"],
        "tinta": ["তিনটা"],
        "baba": ["বাবা"],
        "abba": ["আব্বা"],
        "ma": ["মা"],
        "amma": ["আম্মা"],
        "bhai": ["ভাই"],
        "vai": ["ভাই"],
        "bon": ["বোন"],
        "apu": ["আপু"],
        "bondhu": ["বন্ধু"],
        "bari": ["বাড়ি", "বাড়ি"],
        "basha": ["বাসা"],
        "basa": ["বাসা"],
        "ghor": ["ঘর"],
        "rasta": ["রাস্তা"],
        "pani": ["পানি"],
        "jol": ["জল"],
        "bhat": ["ভাত"],
        "vat": ["ভাত"],
        "cha": ["চা"],
        "khabar": ["খাবার"],
        "taka": ["টাকা"],
        "poisha": ["পয়সা"],
        "dam": ["দাম"],
        "boi": ["বই"],
        "kolom": ["কলম"],
        "chobi": ["ছবি"],
        "gan": ["গান"],
        "gaan": ["গান"],
        "school": ["স্কুল"],
        "college": ["কলেজ"],
        "office": ["অফিস"],
        "phone": ["ফোন"],
        "mobile": ["মোবাইল"],
        "tablet": ["ট্যাবলেট"],
        "camera": ["ক্যামেরা"],
        "keyboard": ["কীবোর্ড"],
        "battery": ["ব্যাটারি"],
        "computer": ["কম্পিউটার"],
        "internet": ["ইন্টারনেট"],
        "somossa": ["সমস্যা"],
        "shomoshsha": ["সমস্যা"],
        "somadhan": ["সমাধান"],
        "shomadhan": ["সমাধান"],
        "dorkar": ["দরকার"],
        "proyojon": ["প্রয়োজন"],
        "jodi": ["যদি"],
        "tobe": ["তবে"],
        "kintu": ["কিন্তু"],
        "ar": ["আর"],
        "aar": ["আর"],
        "ebong": ["এবং"],
        "ba": ["বা"],
        "othoba": ["অথবা"],
        "karon": ["কারণ"],
        "jonno": ["জন্য"],
        "sathe": ["সাথে"],
        "shathe": ["সাথে"],
        "theke": ["থেকে"],
        "porjonto": ["পর্যন্ত"],
        "moddhe": ["মধ্যে"],
        "upore": ["উপরে"],
        "niche": ["নিচে"],
        "age": ["আগে"],
        "pore": ["পরে"],
        "asole": ["আসলে"],
        "ashole": ["আসলে"],
        "hoyto": ["হয়তো"],
        "oboshshoi": ["অবশ্যই"],
        "nischoy": ["নিশ্চয়"],
        "korte": ["করতে"],
        "korchi": ["করছি"],
        "korcho": ["করছো"],
        "korbo": ["করব", "করবো"],
        "kore": ["করে"],
        "koro": ["করো"],
        "kora": ["করা"],
        "korlam": ["করলাম"],
        "hobe": ["হবে"],
        "hoy": ["হয়", "হয়"],
        "hoyeche": ["হয়েছে"],
        "hoise": ["হইছে", "হয়েছে"],
        "chilo": ["ছিল"],
        "chilam": ["ছিলাম"],
        "jabo": ["যাব", "যাবো"],
        "jao": ["যাও"],
        "jai": ["যাই"],
        "jacchi": ["যাচ্ছি"],
        "jachi": ["যাচ্ছি"],
        "asho": ["আসো"],
        "ashbo": ["আসব", "আসবো"],
        "asbo": ["আসব", "আসবো"],
        "ashchi": ["আসছি"],
        "aschi": ["আসছি"],
        "cholo": ["চলো"],
        "dekho": ["দেখো"],
        "dekhi": ["দেখি"],
        "dekhbo": ["দেখব", "দেখবো"],
        "dekhchi": ["দেখছি"],
        "bolo": ["বলো"],
        "boli": ["বলি"],
        "bolchi": ["বলছি"],
        "bolbo": ["বলব", "বলবো"],
        "shono": ["শোনো"],
        "shuno": ["শোনো", "শুনো"],
        "likho": ["লিখো", "লেখো"],
        "likhi": ["লিখি"],
        "likhchi": ["লিখছি"],
        "pori": ["পড়ি"],
        "porchi": ["পড়ছি"],
        "porashona": ["পড়াশোনা"],
        "khai": ["খাই"],
        "khao": ["খাও"],
        "khacchi": ["খাচ্ছি"],
        "ghuma": ["ঘুমা"],
        "ghumabo": ["ঘুমাবো"],
        "bujhi": ["বুঝি"],
        "bujhechi": ["বুঝেছি"],
        "bujhlam": ["বুঝলাম"],
        "jani": ["জানি"],
        "janina": ["জানিনা"],
        "chai": ["চাই"],
        "chao": ["চাও"],
        "lagbe": ["লাগবে"],
        "lage": ["লাগে"],
        "pari": ["পারি"],
        "paro": ["পারো"],
        "parbo": ["পারব", "পারবো"],
        "parina": ["পারিনা"],
        "thako": ["থাকো"],
        "thaki": ["থাকি"],
        "thakbo": ["থাকব", "থাকবো"],
        "please": ["প্লিজ"],
        "sorry": ["সরি"],
        "ok": ["ওকে"],
        "thanks": ["থ্যাংকস", "ধন্যবাদ"],
        "hello": ["হ্যালো"],
        "hi": ["হাই"],
        "bye": ["বাই"],
    ]

    private struct TokenRule {
        let latin: String
        let bangla: String
        let kar: String?
        let isVowel: Bool
        let isConsonant: Bool
    }

    // Longest-match phonetic rules modeled on Avro Phonetic
    private static let rules: [TokenRule] = [
        // 3+ letter sequences
        TokenRule(latin: "chh", bangla: "ছ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "ksh", bangla: "ক্ষ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "rri", bangla: "ঋ", kar: "ৃ", isVowel: true, isConsonant: false),
        TokenRule(latin: "ngg", bangla: "ঙ্গ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "ngk", bangla: "ঙ্ক", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "nch", bangla: "ঞ্চ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "njh", bangla: "ঞ্ঝ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "shh", bangla: "ষ", kar: nil, isVowel: false, isConsonant: true),
        // 2-letter vowels & diphthongs
        TokenRule(latin: "OI", bangla: "ঐ", kar: "ৈ", isVowel: true, isConsonant: false),
        TokenRule(latin: "OU", bangla: "ঔ", kar: "ৌ", isVowel: true, isConsonant: false),
        TokenRule(latin: "oi", bangla: "ঐ", kar: "ৈ", isVowel: true, isConsonant: false),
        TokenRule(latin: "ou", bangla: "ঔ", kar: "ৌ", isVowel: true, isConsonant: false),
        TokenRule(latin: "ee", bangla: "ঈ", kar: "ী", isVowel: true, isConsonant: false),
        TokenRule(latin: "oo", bangla: "ঊ", kar: "ূ", isVowel: true, isConsonant: false),
        TokenRule(latin: "aa", bangla: "আ", kar: "া", isVowel: true, isConsonant: false),
        // 2-letter consonants
        TokenRule(latin: "kh", bangla: "খ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "gh", bangla: "ঘ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "Ng", bangla: "ঙ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "ng", bangla: "ং", kar: nil, isVowel: false, isConsonant: false),
        TokenRule(latin: "ch", bangla: "চ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "jh", bangla: "ঝ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "NG", bangla: "ঞ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "Th", bangla: "ঠ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "Dh", bangla: "ঢ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "th", bangla: "থ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "dh", bangla: "ধ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "ph", bangla: "ফ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "bh", bangla: "ভ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "sh", bangla: "শ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "Sh", bangla: "ষ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "Rh", bangla: "ঢ়", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: ",,", bangla: "্", kar: nil, isVowel: false, isConsonant: false),
        // Single vowels
        TokenRule(latin: "a", bangla: "আ", kar: "া", isVowel: true, isConsonant: false),
        TokenRule(latin: "A", bangla: "আ", kar: "া", isVowel: true, isConsonant: false),
        TokenRule(latin: "i", bangla: "ই", kar: "ি", isVowel: true, isConsonant: false),
        TokenRule(latin: "I", bangla: "ঈ", kar: "ী", isVowel: true, isConsonant: false),
        TokenRule(latin: "u", bangla: "উ", kar: "ু", isVowel: true, isConsonant: false),
        TokenRule(latin: "U", bangla: "ঊ", kar: "ূ", isVowel: true, isConsonant: false),
        TokenRule(latin: "e", bangla: "এ", kar: "ে", isVowel: true, isConsonant: false),
        TokenRule(latin: "E", bangla: "এ", kar: "ে", isVowel: true, isConsonant: false),
        TokenRule(latin: "O", bangla: "ও", kar: "ো", isVowel: true, isConsonant: false),
        TokenRule(latin: "o", bangla: "অ", kar: "", isVowel: true, isConsonant: false),
        // Single consonants
        TokenRule(latin: "k", bangla: "ক", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "K", bangla: "খ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "g", bangla: "গ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "G", bangla: "ঘ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "c", bangla: "চ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "C", bangla: "ছ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "j", bangla: "জ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "J", bangla: "ঝ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "T", bangla: "ট", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "D", bangla: "ড", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "N", bangla: "ণ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "t", bangla: "ত", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "d", bangla: "দ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "n", bangla: "ন", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "p", bangla: "প", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "P", bangla: "ফ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "f", bangla: "ফ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "F", bangla: "ফ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "b", bangla: "ব", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "B", bangla: "ভ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "v", bangla: "ভ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "V", bangla: "ভ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "m", bangla: "ম", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "M", bangla: "ম", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "z", bangla: "য", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "Z", bangla: "য", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "r", bangla: "র", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "R", bangla: "ড়", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "l", bangla: "ল", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "L", bangla: "ল", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "S", bangla: "ষ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "s", bangla: "স", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "h", bangla: "হ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "H", bangla: "হ", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "y", bangla: "য়", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "Y", bangla: "য়", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "w", bangla: "ও", kar: nil, isVowel: false, isConsonant: false),
        TokenRule(latin: "x", bangla: "ক্স", kar: nil, isVowel: false, isConsonant: true),
        TokenRule(latin: "q", bangla: "ক", kar: nil, isVowel: false, isConsonant: true),
        // Modifiers & punctuation
        TokenRule(latin: "^", bangla: "ঁ", kar: nil, isVowel: false, isConsonant: false),
        TokenRule(latin: ":", bangla: "ঃ", kar: nil, isVowel: false, isConsonant: false),
        TokenRule(latin: "$", bangla: "৳", kar: nil, isVowel: false, isConsonant: false),
    ]

    static func transliterate(_ input: String, trailingOAsKar: Bool = false) -> String {
        guard !input.isEmpty else { return "" }
        let chars = Array(input)
        var i = 0
        var out = ""
        var prevWasConsonant = false

        while i < chars.count {
            let ch = chars[i]

            if ch == "`" {
                prevWasConsonant = false
                i += 1
                continue
            }

            if let bnDigit = bengaliDigits[ch] {
                out += bnDigit
                prevWasConsonant = false
                i += 1
                continue
            }

            if ch == "." {
                out += "।"
                prevWasConsonant = false
                i += 1
                continue
            }

            // Special phala handling after a consonant: y -> ্য (ja-phala), w -> ্ব (ba-phala)
            if prevWasConsonant && (ch == "y" || ch == "Y") {
                out += "্য"
                prevWasConsonant = true
                i += 1
                continue
            }
            if prevWasConsonant && (ch == "w" || ch == "W") {
                out += "্ব"
                prevWasConsonant = true
                i += 1
                continue
            }

            var matched: TokenRule? = nil
            var matchedLen = 0
            for rule in rules {
                let rLen = rule.latin.count
                if i + rLen <= chars.count {
                    let slice = String(chars[i..<(i + rLen)])
                    if slice == rule.latin {
                        matched = rule
                        matchedLen = rLen
                        break
                    }
                }
            }

            if let rule = matched {
                if rule.isVowel {
                    if prevWasConsonant {
                        if rule.latin == "o" {
                            let isWordEnd = (i + matchedLen == chars.count)
                            if trailingOAsKar && isWordEnd {
                                out += "ো"
                            }
                            // Otherwise 'o' is the inherent vowel separating consonants.
                        } else if let kar = rule.kar {
                            out += kar
                        } else {
                            out += rule.bangla
                        }
                    } else {
                        out += rule.bangla
                    }
                    prevWasConsonant = false
                } else if rule.isConsonant {
                    if prevWasConsonant {
                        out += "্"
                    }
                    out += rule.bangla
                    prevWasConsonant = true
                } else {
                    out += rule.bangla
                    prevWasConsonant = false
                }
                i += matchedLen
            } else {
                out.append(ch)
                prevWasConsonant = false
                i += 1
            }
        }
        return out
    }

    static func candidates(for raw: String) -> [String] {
        guard !raw.isEmpty else { return [] }
        let lower = raw.lowercased()
        var results: [String] = []
        var seen: Set<String> = []

        func appendUnique(_ s: String) {
            if !s.isEmpty && !seen.contains(s) {
                seen.insert(s)
                results.append(s)
            }
        }

        // 1. Exact curated dictionary match
        if let exact = dictionary[lower] {
            for w in exact { appendUnique(w) }
        }

        // 2. Algorithmic Avro transliteration (case-preserved first, then trailing-ো variant)
        let primary = transliterate(raw, trailingOAsKar: false)
        appendUnique(primary)
        if lower.hasSuffix("o") {
            appendUnique(transliterate(raw, trailingOAsKar: true))
        }
        if raw != lower {
            appendUnique(transliterate(lower, trailingOAsKar: false))
        }

        // 3. Prefix completions from curated Bangla dictionary (great for typing speed!)
        if lower.count >= 2 && results.count < 4 {
            let prefixMatches = dictionary.keys
                .filter { $0.hasPrefix(lower) && $0 != lower }
                .sorted { $0.count < $1.count || ($0.count == $1.count && $0 < $1) }
            for key in prefixMatches.prefix(3) {
                if let first = dictionary[key]?.first {
                    appendUnique(first)
                }
                if results.count >= 3 { break }
            }
        }

        // 4. Keep raw Roman text as final fallback chip so user can mix English words seamlessly
        let topThree = Array(results.prefix(3))
        if !topThree.contains(raw) {
            return topThree + [raw]
        }
        return topThree
    }

    static func defaultSuggestions() -> [String] {
        ["আমি", "তুমি", "কেমন", "ভালো"]
    }
}

// MARK: - English Suggestion & Autocorrect Engine (Native Offline NSSpellChecker)

private final class EnglishSuggestionEngine {
    static let shared = EnglishSuggestionEngine()

    private let spellTag: Int = NSSpellChecker.uniqueSpellDocumentTag()

    private static let nextWordMap: [String: [String]] = [
        "i": ["am", "have", "will", "think"],
        "i'm": ["doing", "going", "not", "good"],
        "you": ["are", "can", "have", "want"],
        "how": ["are", "do", "to", "is"],
        "thank": ["you", "you!", "you,"],
        "thanks": ["for", "a", "so"],
        "good": ["morning", "afternoon", "evening", "night"],
        "please": ["let", "send", "check", "help"],
        "can": ["you", "we", "I"],
        "could": ["you", "we", "please"],
        "let": ["me", "us", "you"],
        "on": ["the", "my", "this"],
        "in": ["the", "a", "this"],
        "for": ["the", "you", "your"],
        "to": ["the", "be", "do", "see"],
        "is": ["it", "this", "the", "that"],
        "it": ["is", "was", "will"],
        "this": ["is", "will", "was"],
        "that": ["is", "was", "would"],
        "we": ["are", "can", "will", "have"],
        "hello": ["everyone", "there", "friend"],
        "hi": ["there", "everyone", "how"],
    ]

    private static let quickCommonWords: [String] = [
        "the", "and", "that", "have", "for", "not", "with", "you", "this", "but",
        "from", "they", "would", "there", "their", "what", "about", "which", "when", "make",
        "like", "time", "just", "know", "take", "people", "into", "year", "your", "good",
        "some", "could", "them", "other", "than", "then", "look", "only", "come", "over",
        "think", "also", "back", "after", "work", "first", "well", "even", "want", "because",
        "these", "give", "most", "please", "thanks", "hello", "morning", "today", "tomorrow",
        "working", "update", "keyboard", "battery", "camera", "screen", "tablet", "macOS",
    ]

    func suggestions(for currentWord: String, previousWord: String) -> [String] {
        let trimmed = currentWord.trimmingCharacters(in: .whitespacesAndNewlines)
        if trimmed.isEmpty {
            let prev = previousWord.lowercased()
            if let next = Self.nextWordMap[prev] {
                return Array(next.prefix(4))
            }
            return ["I", "The", "Hello", "Thanks"]
        }

        let checker = NSSpellChecker.shared
        let nsWord = trimmed as NSString
        let range = NSRange(location: 0, length: nsWord.length)
        var out: [String] = []
        var seen: Set<String> = []

        func add(_ s: String) {
            let key = s.lowercased()
            if !s.isEmpty && !seen.contains(key) {
                seen.insert(key)
                out.append(s)
            }
        }

        // 1. Check spelling / autocorrect guess first when >= 2 chars
        if trimmed.count >= 2 {
            let misspelled = checker.checkSpelling(of: trimmed, startingAt: 0, language: "en_US", wrap: false, inSpellDocumentWithTag: spellTag, wordCount: nil)
            if misspelled.location != NSNotFound {
                if let correction = checker.correction(forWordRange: range, in: trimmed, language: "en_US", inSpellDocumentWithTag: spellTag) {
                    add(correction)
                }
                if let guesses = checker.guesses(forWordRange: range, in: trimmed, language: "en_US", inSpellDocumentWithTag: spellTag) {
                    for g in guesses.prefix(2) { add(g) }
                }
            }
        }

        // 2. Fast common prefix completions
        let lower = trimmed.lowercased()
        let keepCap = trimmed.first?.isUppercase == true
        for word in Self.quickCommonWords where word.lowercased().hasPrefix(lower) {
            let formatted = keepCap ? word.prefix(1).uppercased() + word.dropFirst() : word
            add(formatted)
            if out.count >= 3 { break }
        }

        // 3. Native macOS dictionary completions
        if out.count < 4, let comps = checker.completions(forPartialWordRange: range, in: trimmed, language: "en_US", inSpellDocumentWithTag: spellTag) {
            for c in comps.prefix(5) {
                add(c)
                if out.count >= 4 { break }
            }
        }

        if out.isEmpty {
            add(trimmed)
        }
        return Array(out.prefix(4))
    }
}

// MARK: - Gboard Clipboard History Manager

private final class ClipboardHistoryManager {
    struct Entry: Equatable {
        let id: UUID
        let text: String
        var pinned: Bool
    }

    static let shared = ClipboardHistoryManager()
    private(set) var entries: [Entry] = []
    private var lastChangeCount: Int = NSPasteboard.general.changeCount
    var ignoreUntilUptime: TimeInterval = 0
    var onChange: (() -> Void)?

    private init() {
        captureIfNeeded(force: true)
    }

    func captureIfNeeded(force: Bool = false) {
        let pb = NSPasteboard.general
        let cur = pb.changeCount
        if !force && cur == lastChangeCount { return }
        lastChangeCount = cur
        if !force && ProcessInfo.processInfo.systemUptime < ignoreUntilUptime { return }
        guard let str = pb.string(forType: .string) else { return }
        let clean = str.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !clean.isEmpty, clean.count <= 4000 else { return }
        record(str)
    }

    func record(_ text: String) {
        if let idx = entries.firstIndex(where: { $0.text == text }) {
            let item = entries.remove(at: idx)
            entries.insert(item, at: 0)
        } else {
            entries.insert(Entry(id: UUID(), text: text, pinned: false), at: 0)
        }
        sortAndTrim()
        onChange?()
    }

    func togglePin(id: UUID) {
        guard let idx = entries.firstIndex(where: { $0.id == id }) else { return }
        entries[idx].pinned.toggle()
        sortAndTrim()
        onChange?()
    }

    func remove(id: UUID) {
        entries.removeAll { $0.id == id }
        onChange?()
    }

    func clearUnpinned() {
        entries.removeAll { !$0.pinned }
        onChange?()
    }

    private func sortAndTrim() {
        let pinned = entries.filter { $0.pinned }
        let regular = Array(entries.filter { !$0.pinned }.prefix(18))
        entries = pinned + regular
    }
}

// MARK: - Non-Activating Floating Panel

private final class TouchKeyboardPanel: NSPanel {
    override var canBecomeKey: Bool { false }
    override var canBecomeMain: Bool { false }

    init(frame: NSRect) {
        super.init(
            contentRect: frame,
            styleMask: [.nonactivatingPanel, .borderless],
            backing: .buffered,
            defer: false
        )
        isFloatingPanel = true
        becomesKeyOnlyIfNeeded = true
        hidesOnDeactivate = false
        level = .statusBar
        collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary, .ignoresCycle]
        isOpaque = false
        backgroundColor = .clear
        hasShadow = true
        isMovable = false
        ignoresMouseEvents = false
    }
}

// MARK: - Drag Handle Bar

private final class DragBarView: NSView {
    var onDragDelta: ((NSPoint) -> Void)?
    var onDoubleClick: (() -> Void)?
    var onRotateTap: (() -> Void)?
    var onRotationLockTap: (() -> Void)?
    var onOneHandedTap: (() -> Void)?
    var rotationLocked: Bool = false { didSet { needsDisplay = true } }
    var oneHandedMode: OneHandedMode = .full { didSet { needsDisplay = true } }
    var languageTag: String = "EN" { didSet { needsDisplay = true } }
    private var dragStartScreen: NSPoint?

    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }

    private var oneHandedButtonRect: NSRect {
        NSRect(x: 10, y: 1, width: 46, height: bounds.height - 2)
    }

    private var rotateButtonRect: NSRect {
        NSRect(x: bounds.width - 44, y: 1, width: 34, height: bounds.height - 2)
    }

    private var lockButtonRect: NSRect {
        NSRect(x: bounds.width - 88, y: 1, width: 40, height: bounds.height - 2)
    }

    override func draw(_ dirtyRect: NSRect) {
        super.draw(dirtyRect)

        // Left: One-Handed mode toggle
        let ohRect = oneHandedButtonRect
        let ohTitle: String
        switch oneHandedMode {
        case .full: ohTitle = "◧ 1H"
        case .right: ohTitle = "◨ R"
        case .left: ohTitle = "◧ L"
        }
        let ohAttrs: [NSAttributedString.Key: Any] = [
            .font: NSFont.systemFont(ofSize: 10.5, weight: .semibold),
            .foregroundColor: oneHandedMode != .full
                ? NSColor.controlAccentColor
                : NSColor.labelColor.withAlphaComponent(0.55),
        ]
        let ohStr = ohTitle as NSString
        let ohSz = ohStr.size(withAttributes: ohAttrs)
        ohStr.draw(at: NSPoint(x: ohRect.midX - ohSz.width * 0.5, y: ohRect.midY - ohSz.height * 0.5), withAttributes: ohAttrs)

        // Center pill
        let pillW: CGFloat = 42
        let pillH: CGFloat = 4.2
        let rect = NSRect(
            x: (bounds.width - pillW) * 0.5,
            y: (bounds.height - pillH) * 0.5,
            width: pillW,
            height: pillH
        )
        NSColor.labelColor.withAlphaComponent(0.28).setFill()
        NSBezierPath(roundedRect: rect, xRadius: pillH * 0.5, yRadius: pillH * 0.5).fill()

        // Right: Rotation Lock & Quick Rotate
        let lockRect = lockButtonRect
        let lockAttrs: [NSAttributedString.Key: Any] = [
            .font: NSFont.systemFont(ofSize: 10.5, weight: .semibold),
            .foregroundColor: rotationLocked
                ? NSColor.controlAccentColor
                : NSColor.labelColor.withAlphaComponent(0.55),
        ]
        let lockLabel = (rotationLocked ? "LOCK" : "AUTO") as NSString
        let lockSize = lockLabel.size(withAttributes: lockAttrs)
        lockLabel.draw(
            at: NSPoint(x: lockRect.midX - lockSize.width * 0.5, y: lockRect.midY - lockSize.height * 0.5),
            withAttributes: lockAttrs
        )

        let btnRect = rotateButtonRect
        let attrs: [NSAttributedString.Key: Any] = [
            .font: NSFont.systemFont(ofSize: 12, weight: .semibold),
            .foregroundColor: NSColor.labelColor.withAlphaComponent(0.65),
        ]
        let label = "⟳" as NSString
        let size = label.size(withAttributes: attrs)
        label.draw(
            at: NSPoint(x: btnRect.midX - size.width * 0.5, y: btnRect.midY - size.height * 0.5 - 0.5),
            withAttributes: attrs
        )
    }

    override func mouseDown(with event: NSEvent) {
        let pt = convert(event.locationInWindow, from: nil)
        if oneHandedButtonRect.contains(pt) {
            onOneHandedTap?()
            return
        }
        if lockButtonRect.contains(pt) {
            onRotationLockTap?()
            return
        }
        if rotateButtonRect.contains(pt) {
            onRotateTap?()
            return
        }
        if event.clickCount == 2 {
            onDoubleClick?()
            return
        }
        dragStartScreen = NSEvent.mouseLocation
    }

    override func mouseDragged(with event: NSEvent) {
        guard let prev = dragStartScreen else { return }
        let cur = NSEvent.mouseLocation
        dragStartScreen = cur
        onDragDelta?(NSPoint(x: cur.x - prev.x, y: cur.y - prev.y))
    }

    override func mouseUp(with event: NSEvent) {
        dragStartScreen = nil
    }
}

// MARK: - Gboard Smart Suggestion Strip + Toolbar View

private enum GboardToolbarAction: Sendable {
    case writingTools
    case emoji
    case clipboard
    case textEdit
    case languageQuick
}

private final class SuggestionChipView: NSView {
    var title: String = "" { didSet { needsDisplay = true } }
    var isPrimary: Bool = false { didSet { needsDisplay = true } }
    var isBadge: Bool = false { didSet { needsDisplay = true } }
    var onTap: (() -> Void)?
    private var pressed: Bool = false

    override init(frame frameRect: NSRect) {
        super.init(frame: frameRect)
        wantsLayer = true
    }

    required init?(coder: NSCoder) { nil }
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }

    override func draw(_ dirtyRect: NSRect) {
        super.draw(dirtyRect)
        guard !title.isEmpty else { return }
        let dark = effectiveAppearance.bestMatch(from: [.darkAqua, .aqua]) == .darkAqua
        let bg: NSColor
        let fg: NSColor
        if isBadge {
            bg = NSColor.controlAccentColor.withAlphaComponent(0.22)
            fg = dark ? NSColor.white : NSColor.controlAccentColor
        } else if isPrimary {
            bg = pressed
                ? NSColor.controlAccentColor.blended(withFraction: 0.25, of: .black) ?? NSColor.controlAccentColor
                : NSColor.controlAccentColor.withAlphaComponent(dark ? 0.34 : 0.16)
            fg = dark ? NSColor.white : NSColor.controlAccentColor
        } else if pressed {
            bg = dark ? NSColor(white: 0.42, alpha: 0.95) : NSColor(white: 0.80, alpha: 0.95)
            fg = dark ? .white : .black
        } else {
            bg = dark ? NSColor(white: 0.23, alpha: 0.86) : NSColor(white: 0.93, alpha: 0.94)
            fg = dark ? NSColor(white: 0.95, alpha: 1.0) : NSColor(white: 0.12, alpha: 1.0)
        }

        let rect = bounds.insetBy(dx: 0.5, dy: 0.5)
        let path = NSBezierPath(roundedRect: rect, xRadius: rect.height * 0.46, yRadius: rect.height * 0.46)
        bg.setFill()
        path.fill()
        if isPrimary || isBadge {
            NSColor.controlAccentColor.withAlphaComponent(dark ? 0.50 : 0.35).setStroke()
        } else {
            NSColor.labelColor.withAlphaComponent(dark ? 0.15 : 0.09).setStroke()
        }
        path.lineWidth = 0.7
        path.stroke()

        let para = NSMutableParagraphStyle()
        para.alignment = .center
        para.lineBreakMode = .byTruncatingTail
        let fontSize: CGFloat = title.count > 14 ? 11.5 : 13.0
        let attrs: [NSAttributedString.Key: Any] = [
            .font: NSFont.systemFont(ofSize: fontSize, weight: (isPrimary || isBadge) ? .semibold : .medium),
            .foregroundColor: fg,
            .paragraphStyle: para,
        ]
        let str = title as NSString
        let sz = str.size(withAttributes: attrs)
        let drawRect = NSRect(x: 6, y: (bounds.height - sz.height) * 0.5 - 0.5, width: max(4, bounds.width - 12), height: sz.height + 2)
        str.draw(in: drawRect, withAttributes: attrs)
    }

    override func mouseDown(with event: NSEvent) {
        guard !title.isEmpty && !isBadge else { return }
        pressed = true
        needsDisplay = true
    }

    override func mouseUp(with event: NSEvent) {
        let wasPressed = pressed
        pressed = false
        needsDisplay = true
        if wasPressed {
            let pt = convert(event.locationInWindow, from: nil)
            if bounds.insetBy(dx: -4, dy: -4).contains(pt) {
                onTap?()
            }
        }
    }
}

private final class ToolbarIconButton: NSView {
    var title: String { didSet { needsDisplay = true } }
    var isActive: Bool = false { didSet { needsDisplay = true } }
    var isAccent: Bool = false { didSet { needsDisplay = true } }
    var onTap: (() -> Void)?
    private var pressed: Bool = false

    init(title: String, isAccent: Bool = false) {
        self.title = title
        self.isAccent = isAccent
        super.init(frame: .zero)
        wantsLayer = true
    }

    required init?(coder: NSCoder) { nil }
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }

    override func draw(_ dirtyRect: NSRect) {
        super.draw(dirtyRect)
        let dark = effectiveAppearance.bestMatch(from: [.darkAqua, .aqua]) == .darkAqua
        let bg: NSColor
        let fg: NSColor
        if isActive || isAccent {
            bg = pressed
                ? NSColor.controlAccentColor.blended(withFraction: 0.25, of: .black) ?? NSColor.controlAccentColor
                : NSColor.controlAccentColor.withAlphaComponent(isActive ? 0.95 : 0.86)
            fg = .white
        } else if pressed {
            bg = dark ? NSColor(white: 0.42, alpha: 0.96) : NSColor(white: 0.78, alpha: 0.96)
            fg = dark ? .white : .black
        } else {
            bg = dark ? NSColor(white: 0.25, alpha: 0.90) : NSColor(white: 0.90, alpha: 0.95)
            fg = dark ? NSColor(white: 0.95, alpha: 1.0) : NSColor(white: 0.14, alpha: 1.0)
        }

        let rect = bounds.insetBy(dx: 0.5, dy: 0.5)
        let path = NSBezierPath(roundedRect: rect, xRadius: rect.height * 0.45, yRadius: rect.height * 0.45)
        bg.setFill()
        path.fill()
        NSColor.labelColor.withAlphaComponent(dark ? 0.16 : 0.10).setStroke()
        path.lineWidth = 0.65
        path.stroke()

        let attrs: [NSAttributedString.Key: Any] = [
            .font: NSFont.systemFont(ofSize: title.count > 2 ? 11.5 : 13.5, weight: .semibold),
            .foregroundColor: fg,
        ]
        let str = title as NSString
        let sz = str.size(withAttributes: attrs)
        str.draw(at: NSPoint(x: (bounds.width - sz.width) * 0.5, y: (bounds.height - sz.height) * 0.5 - 0.5), withAttributes: attrs)
    }

    override func mouseDown(with event: NSEvent) {
        pressed = true
        needsDisplay = true
    }

    override func mouseUp(with event: NSEvent) {
        let wasPressed = pressed
        pressed = false
        needsDisplay = true
        if wasPressed {
            let pt = convert(event.locationInWindow, from: nil)
            if bounds.insetBy(dx: -4, dy: -4).contains(pt) {
                onTap?()
            }
        }
    }
}

private final class GboardSuggestionStripView: NSView {
    var onSelectSuggestion: ((String) -> Void)?
    var onToolbarAction: ((GboardToolbarAction) -> Void)?

    private let composingChip = SuggestionChipView(frame: .zero)
    private var suggestionChips: [SuggestionChipView] = []
    private let wtBtn = ToolbarIconButton(title: "✨", isAccent: true)
    private let emojiBtn = ToolbarIconButton(title: "😀")
    private let clipBtn = ToolbarIconButton(title: "📋")
    private let editBtn = ToolbarIconButton(title: "✥")
    private let langBtn = ToolbarIconButton(title: "EN")

    private var composingText: String = ""
    private var statusMessage: String?
    private var suggestions: [String] = []
    private var activeDrawer: KeyboardDrawerMode = .keys

    override init(frame frameRect: NSRect) {
        super.init(frame: frameRect)
        composingChip.isBadge = true
        addSubview(composingChip)

        for idx in 0..<4 {
            let chip = SuggestionChipView(frame: .zero)
            chip.onTap = { [weak self] in
                guard let self = self, idx < self.suggestions.count else { return }
                self.onSelectSuggestion?(self.suggestions[idx])
            }
            addSubview(chip)
            suggestionChips.append(chip)
        }

        wtBtn.onTap = { [weak self] in self?.onToolbarAction?(.writingTools) }
        emojiBtn.onTap = { [weak self] in self?.onToolbarAction?(.emoji) }
        clipBtn.onTap = { [weak self] in self?.onToolbarAction?(.clipboard) }
        editBtn.onTap = { [weak self] in self?.onToolbarAction?(.textEdit) }
        langBtn.onTap = { [weak self] in self?.onToolbarAction?(.languageQuick) }

        for btn in [wtBtn, emojiBtn, clipBtn, editBtn, langBtn] {
            addSubview(btn)
        }
        layoutBar()
    }

    required init?(coder: NSCoder) { nil }
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }

    func update(
        composing: String,
        suggestions: [String],
        language: KeyboardLanguage,
        drawer: KeyboardDrawerMode,
        status: String?
    ) {
        self.composingText = composing
        self.suggestions = suggestions
        self.activeDrawer = drawer
        self.statusMessage = status

        langBtn.title = language.shortCode
        wtBtn.isActive = (drawer == .writingTools)
        emojiBtn.isActive = (drawer == .emoji)
        clipBtn.isActive = (drawer == .clipboard)
        editBtn.isActive = (drawer == .textEdit)

        if let st = status, !st.isEmpty {
            composingChip.title = st
            composingChip.isHidden = false
            for chip in suggestionChips { chip.isHidden = true }
        } else {
            let hasComp = !composing.isEmpty
            composingChip.title = hasComp ? composing : ""
            composingChip.isHidden = !hasComp

            let maxChips = hasComp ? 3 : 4
            for (idx, chip) in suggestionChips.enumerated() {
                if idx < min(maxChips, suggestions.count) {
                    chip.title = suggestions[idx]
                    chip.isPrimary = (idx == 0 && (hasComp || suggestions.count > 1))
                    chip.isHidden = false
                } else {
                    chip.title = ""
                    chip.isHidden = true
                }
            }
        }
        layoutBar()
    }

    override func layout() {
        super.layout()
        layoutBar()
    }

    private func layoutBar() {
        let h = max(22, bounds.height - 2)
        let gap: CGFloat = 5
        let iconW: CGFloat = bounds.width < 460 ? 32 : 38
        let langW: CGFloat = bounds.width < 460 ? 36 : 44
        let tools: [(ToolbarIconButton, CGFloat)] = [
            (wtBtn, iconW),
            (emojiBtn, iconW),
            (clipBtn, iconW),
            (editBtn, iconW),
            (langBtn, langW),
        ]
        let rightTotalW = tools.reduce(CGFloat(0)) { $0 + $1.1 } + gap * CGFloat(tools.count)
        let leftW = max(80, bounds.width - rightTotalW - 4)

        var rx = bounds.width - rightTotalW + gap
        for (btn, w) in tools {
            btn.frame = NSRect(x: rx, y: 1, width: w, height: h)
            rx += w + gap
        }

        if let st = statusMessage, !st.isEmpty {
            composingChip.frame = NSRect(x: 0, y: 1, width: leftW, height: h)
            return
        }

        var x: CGFloat = 0
        var availW = leftW
        if !composingText.isEmpty {
            let compW = min(max(62, CGFloat(composingText.count) * 8.5 + 22), leftW * 0.30)
            composingChip.frame = NSRect(x: x, y: 1, width: compW, height: h)
            x += compW + gap
            availW = max(40, leftW - compW - gap)
        }

        let visibleChips = suggestionChips.filter { !$0.isHidden }
        guard !visibleChips.isEmpty else { return }
        let chipW = max(36, (availW - gap * CGFloat(visibleChips.count - 1)) / CGFloat(visibleChips.count))
        for chip in visibleChips {
            chip.frame = NSRect(x: x, y: 1, width: chipW, height: h)
            x += chipW + gap
        }
    }
}

// MARK: - Tactile Key View (With Gboard Spacebar Glide & Backspace Swipe-Delete-Word!)

private final class KeyButtonView: NSView {
    let spec: KeySpec
    var displayTitle: String = "" {
        didSet {
            if displayTitle != oldValue { needsDisplay = true }
        }
    }
    var subLabel: String = "" {
        didSet {
            if subLabel != oldValue { needsDisplay = true }
        }
    }
    var isActiveHighlight: Bool = false {
        didSet {
            if isActiveHighlight != oldValue { needsDisplay = true }
        }
    }
    var isAccent: Bool = false {
        didSet {
            if isAccent != oldValue { needsDisplay = true }
        }
    }
    var onPress: ((KeySpec) -> Void)?
    var onAlternatePress: ((KeySpec) -> Void)?
    var onSpaceGlideStep: ((Int) -> Void)?
    var onBackspaceWordDelete: (() -> Void)?

    private var pressed: Bool = false
    private var repeatDelayTimer: Timer?
    private var repeatFireTimer: Timer?
    private var longPressTimer: Timer?
    private var longPressFired: Bool = false
    private var dragStartX: CGFloat = 0
    private var dragAccumX: CGFloat = 0
    private var didGlide: Bool = false

    init(spec: KeySpec) {
        self.spec = spec
        super.init(frame: .zero)
        wantsLayer = true
    }

    required init?(coder: NSCoder) { nil }

    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }

    private var isRepeatable: Bool {
        switch spec.action {
        case .backspace: return true
        case .special(_, _, let rep, _): return rep
        default: return false
        }
    }

    private var isSpaceKey: Bool {
        if case .space = spec.action { return true }
        return false
    }

    private var isBackspaceKey: Bool {
        if case .backspace = spec.action { return true }
        return false
    }

    private var hasAlternateAction: Bool {
        switch spec.action {
        case .char(_, _, _, let alt): return alt != nil
        case .languageSwitch: return true
        default: return false
        }
    }

    override func mouseDown(with event: NSEvent) {
        pressed = true
        longPressFired = false
        didGlide = false
        dragStartX = NSEvent.mouseLocation.x
        dragAccumX = 0
        needsDisplay = true

        // Right-click on language switch or char key triggers alternate action immediately.
        if event.type == .rightMouseDown && hasAlternateAction {
            longPressFired = true
            onAlternatePress?(spec)
            return
        }

        // Spacebar delays commit until mouseUp so gliding finger moves cursor instead of inserting spaces.
        if isSpaceKey {
            return
        }

        if hasAlternateAction {
            longPressTimer?.invalidate()
            longPressTimer = Timer.scheduledTimer(withTimeInterval: 0.42, repeats: false) { [weak self] _ in
                guard let self = self, self.pressed, !self.didGlide else { return }
                self.longPressFired = true
                self.onAlternatePress?(self.spec)
            }
            return
        }

        onPress?(spec)

        if isRepeatable {
            stopRepeat()
            repeatDelayTimer = Timer.scheduledTimer(withTimeInterval: 0.40, repeats: false) { [weak self] _ in
                guard let self = self, self.pressed, !self.didGlide else { return }
                self.repeatFireTimer = Timer.scheduledTimer(withTimeInterval: 0.055, repeats: true) { [weak self] _ in
                    guard let self = self, self.pressed, !self.didGlide else { return }
                    self.onPress?(self.spec)
                }
            }
        }
    }

    override func rightMouseDown(with event: NSEvent) {
        if hasAlternateAction {
            onAlternatePress?(spec)
        }
    }

    override func mouseDragged(with event: NSEvent) {
        guard pressed else { return }
        let curX = NSEvent.mouseLocation.x
        let dx = curX - dragStartX
        dragStartX = curX

        if isSpaceKey {
            dragAccumX += dx
            let stepPx: CGFloat = 14.0
            if abs(dragAccumX) >= stepPx {
                didGlide = true
                let steps = Int(dragAccumX / stepPx)
                dragAccumX -= CGFloat(steps) * stepPx
                onSpaceGlideStep?(steps)
            }
        } else if isBackspaceKey {
            dragAccumX += dx
            if dragAccumX <= -36.0 {
                didGlide = true
                stopRepeat()
                dragAccumX = 0
                onBackspaceWordDelete?()
            }
        }
    }

    override func mouseUp(with event: NSEvent) {
        stopRepeat()
        longPressTimer?.invalidate()
        longPressTimer = nil
        let wasPressed = pressed
        let firedAlt = longPressFired
        let glided = didGlide
        pressed = false
        longPressFired = false
        didGlide = false
        needsDisplay = true

        if wasPressed && !firedAlt && !glided {
            if isSpaceKey || hasAlternateAction {
                let pt = convert(event.locationInWindow, from: nil)
                if bounds.insetBy(dx: -8, dy: -8).contains(pt) {
                    onPress?(spec)
                }
            }
        }
    }

    override func mouseExited(with event: NSEvent) {
        if isSpaceKey || isBackspaceKey { return }
        stopRepeat()
        longPressTimer?.invalidate()
        longPressTimer = nil
        if pressed {
            pressed = false
            needsDisplay = true
        }
    }

    private func stopRepeat() {
        repeatDelayTimer?.invalidate()
        repeatDelayTimer = nil
        repeatFireTimer?.invalidate()
        repeatFireTimer = nil
    }

    override func draw(_ dirtyRect: NSRect) {
        let isDark = effectiveAppearance.bestMatch(from: [.darkAqua, .aqua]) == .darkAqua
        let insetRect = bounds.insetBy(dx: 0.5, dy: 0.5)
        let path = NSBezierPath(roundedRect: insetRect, xRadius: 8.5, yRadius: 8.5)

        let bg: NSColor
        let fg: NSColor
        if isAccent || isActiveHighlight {
            bg = pressed ? NSColor.controlAccentColor.blended(withFraction: 0.22, of: .black) ?? NSColor.controlAccentColor
                         : NSColor.controlAccentColor
            fg = NSColor.white
        } else if spec.isFunction {
            if isDark {
                bg = pressed ? NSColor(white: 0.42, alpha: 0.95) : NSColor(white: 0.24, alpha: 0.92)
                fg = NSColor.white
            } else {
                bg = pressed ? NSColor(white: 0.68, alpha: 0.96) : NSColor(white: 0.80, alpha: 0.94)
                fg = NSColor.labelColor
            }
        } else {
            if isDark {
                bg = pressed ? NSColor(white: 0.52, alpha: 0.98) : NSColor(white: 0.34, alpha: 0.95)
                fg = NSColor.white
            } else {
                bg = pressed ? NSColor(white: 0.84, alpha: 0.98) : NSColor(white: 0.99, alpha: 0.98)
                fg = NSColor.labelColor
            }
        }

        // Subtle tactile keycap shadow lip
        let lipRect = NSRect(x: insetRect.minX, y: insetRect.minY - 0.5, width: insetRect.width, height: insetRect.height)
        NSColor.black.withAlphaComponent(isDark ? 0.38 : 0.16).setFill()
        NSBezierPath(roundedRect: lipRect, xRadius: 8.5, yRadius: 8.5).fill()

        bg.setFill()
        path.fill()

        NSColor.white.withAlphaComponent(isDark ? 0.10 : 0.45).setStroke()
        path.lineWidth = 0.75
        path.stroke()

        // Optional Gboard corner sub-label (long-press hint)
        if !subLabel.isEmpty && bounds.width >= 30 && bounds.height >= 34 {
            let subAttrs: [NSAttributedString.Key: Any] = [
                .font: NSFont.systemFont(ofSize: 9.0, weight: .medium),
                .foregroundColor: fg.withAlphaComponent(0.48),
            ]
            let sStr = subLabel as NSString
            let sSz = sStr.size(withAttributes: subAttrs)
            sStr.draw(at: NSPoint(x: bounds.width - sSz.width - 4.5, y: bounds.height - sSz.height - 2.0), withAttributes: subAttrs)
        }

        let fontSize: CGFloat = displayTitle.count > 3 ? 13.0 : (displayTitle.count > 2 ? 13.5 : (spec.isFunction ? 15.5 : 18.0))
        let weight: NSFont.Weight = (isAccent || spec.isFunction) ? .medium : .regular
        let attrs: [NSAttributedString.Key: Any] = [
            .font: NSFont.systemFont(ofSize: fontSize, weight: weight),
            .foregroundColor: fg,
        ]
        let str = displayTitle as NSString
        let size = str.size(withAttributes: attrs)
        let drawPoint = NSPoint(
            x: (bounds.width - size.width) * 0.5,
            y: (bounds.height - size.height) * 0.5 + 0.5
        )
        str.draw(at: drawPoint, withAttributes: attrs)
    }
}

// MARK: - Keyboard Layout Definitions (English, Bangla Phonetic, Direct Bangla, Numbers, Symbols)

private enum KeyboardLayouts {
    static func rows(for language: KeyboardLanguage, page: Int, showNumberRow: Bool) -> [[KeySpec]] {
        let full: [[KeySpec]]
        if page == 1 {
            full = numbersPage(banglaDigits: language != .english)
        } else if page == 2 {
            full = symbolsPage()
        } else if language == .banglaDirect {
            full = banglaDirectPage()
        } else {
            full = qwertyPage(banglaPhonetic: language == .banglaPhonetic)
        }
        if !showNumberRow && full.count == 5 {
            return Array(full.dropFirst())
        }
        return full
    }

    private static func qwertyPage(banglaPhonetic: Bool) -> [[KeySpec]] {
        [
            [
                KeySpec(.special(title: "esc", keyCode: 0x35), weight: 1.05, isFunction: true),
                KeySpec(.special(title: "tab", keyCode: 0x30), weight: 1.05, isFunction: true),
                KeySpec(.char(lower: banglaPhonetic ? "১" : "1", upper: "!", keyCode: 0x12, alt: banglaPhonetic ? "1" : "!")),
                KeySpec(.char(lower: banglaPhonetic ? "২" : "2", upper: "@", keyCode: 0x13, alt: banglaPhonetic ? "2" : "@")),
                KeySpec(.char(lower: banglaPhonetic ? "৩" : "3", upper: "#", keyCode: 0x14, alt: banglaPhonetic ? "3" : "#")),
                KeySpec(.char(lower: banglaPhonetic ? "৪" : "4", upper: "$", keyCode: 0x15, alt: banglaPhonetic ? "4" : "৳")),
                KeySpec(.char(lower: banglaPhonetic ? "৫" : "5", upper: "%", keyCode: 0x17, alt: banglaPhonetic ? "5" : "%")),
                KeySpec(.char(lower: banglaPhonetic ? "৬" : "6", upper: "^", keyCode: 0x16, alt: banglaPhonetic ? "6" : "^")),
                KeySpec(.char(lower: banglaPhonetic ? "৭" : "7", upper: "&", keyCode: 0x1A, alt: banglaPhonetic ? "7" : "&")),
                KeySpec(.char(lower: banglaPhonetic ? "৮" : "8", upper: "*", keyCode: 0x1C, alt: banglaPhonetic ? "8" : "*")),
                KeySpec(.char(lower: banglaPhonetic ? "৯" : "9", upper: "(", keyCode: 0x19, alt: banglaPhonetic ? "9" : "(")),
                KeySpec(.char(lower: banglaPhonetic ? "০" : "0", upper: ")", keyCode: 0x1D, alt: banglaPhonetic ? "0" : ")")),
                KeySpec(.special(title: "←", keyCode: 0x7B, repeatable: true), weight: 0.9, isFunction: true),
                KeySpec(.special(title: "↑", keyCode: 0x7E, repeatable: true), weight: 0.9, isFunction: true),
                KeySpec(.special(title: "↓", keyCode: 0x7D, repeatable: true), weight: 0.9, isFunction: true),
                KeySpec(.special(title: "→", keyCode: 0x7C, repeatable: true), weight: 0.9, isFunction: true),
            ],
            [
                KeySpec(.char(lower: "q", upper: "Q", keyCode: 0x0C, alt: "1")),
                KeySpec(.char(lower: "w", upper: "W", keyCode: 0x0D, alt: "2")),
                KeySpec(.char(lower: "e", upper: "E", keyCode: 0x0E, alt: "3")),
                KeySpec(.char(lower: "r", upper: "R", keyCode: 0x0F, alt: "4")),
                KeySpec(.char(lower: "t", upper: "T", keyCode: 0x11, alt: "5")),
                KeySpec(.char(lower: "y", upper: "Y", keyCode: 0x10, alt: "6")),
                KeySpec(.char(lower: "u", upper: "U", keyCode: 0x20, alt: "7")),
                KeySpec(.char(lower: "i", upper: "I", keyCode: 0x22, alt: "8")),
                KeySpec(.char(lower: "o", upper: "O", keyCode: 0x1F, alt: "9")),
                KeySpec(.char(lower: "p", upper: "P", keyCode: 0x23, alt: "0")),
                KeySpec(.backspace, weight: 1.5, isFunction: true),
            ],
            [
                KeySpec(.char(lower: "a", upper: "A", keyCode: 0x00, alt: "@")),
                KeySpec(.char(lower: "s", upper: "S", keyCode: 0x01, alt: "#")),
                KeySpec(.char(lower: "d", upper: "D", keyCode: 0x02, alt: "৳")),
                KeySpec(.char(lower: "f", upper: "F", keyCode: 0x03, alt: "_")),
                KeySpec(.char(lower: "g", upper: "G", keyCode: 0x05, alt: "&")),
                KeySpec(.char(lower: "h", upper: "H", keyCode: 0x04, alt: "-")),
                KeySpec(.char(lower: "j", upper: "J", keyCode: 0x26, alt: "+")),
                KeySpec(.char(lower: "k", upper: "K", keyCode: 0x28, alt: "(")),
                KeySpec(.char(lower: "l", upper: "L", keyCode: 0x25, alt: ")")),
                KeySpec(.char(lower: "'", upper: "\"", alt: ":")),
                KeySpec(.special(title: "return", keyCode: 0x24, accent: true), weight: 1.85, isFunction: true),
            ],
            [
                KeySpec(.shift, weight: 1.5, isFunction: true),
                KeySpec(.char(lower: "z", upper: "Z", keyCode: 0x06, alt: "*")),
                KeySpec(.char(lower: "x", upper: "X", keyCode: 0x07, alt: "\"")),
                KeySpec(.char(lower: "c", upper: "C", keyCode: 0x08, alt: "'")),
                KeySpec(.char(lower: "v", upper: "V", keyCode: 0x09, alt: ":")),
                KeySpec(.char(lower: "b", upper: "B", keyCode: 0x0B, alt: ";")),
                KeySpec(.char(lower: "n", upper: "N", keyCode: 0x2D, alt: "!")),
                KeySpec(.char(lower: "m", upper: "M", keyCode: 0x2E, alt: "?")),
                KeySpec(.char(lower: ",", upper: "!", alt: "!")),
                KeySpec(.char(lower: banglaPhonetic ? "।" : ".", upper: "?", alt: banglaPhonetic ? "." : ".com")),
                KeySpec(.shift, weight: 1.5, isFunction: true),
            ],
            [
                KeySpec(.switchPage(1), weight: 1.35, isFunction: true),
                KeySpec(.languageSwitch, weight: 1.30, isFunction: true),
                KeySpec(.commandToggle, weight: 1.05, isFunction: true),
                KeySpec(.space, weight: 4.9),
                KeySpec(.char(lower: "/", upper: "\\", alt: "?")),
                KeySpec(.char(lower: "-", upper: "_", alt: "৳")),
                KeySpec(.dismiss, weight: 1.35, isFunction: true),
            ],
        ]
    }

    // Direct Bangla (Probhat-inspired) touch layout with vowels, kar-forms & conjunct hasanta
    private static func banglaDirectPage() -> [[KeySpec]] {
        [
            [
                KeySpec(.char(lower: "১", upper: "!", alt: "1")),
                KeySpec(.char(lower: "২", upper: "@", alt: "2")),
                KeySpec(.char(lower: "৩", upper: "#", alt: "3")),
                KeySpec(.char(lower: "৪", upper: "৳", alt: "4")),
                KeySpec(.char(lower: "৫", upper: "%", alt: "5")),
                KeySpec(.char(lower: "৬", upper: "ঁ", alt: "6")),
                KeySpec(.char(lower: "৭", upper: "ং", alt: "7")),
                KeySpec(.char(lower: "৮", upper: "ঃ", alt: "8")),
                KeySpec(.char(lower: "৯", upper: "(", alt: "9")),
                KeySpec(.char(lower: "০", upper: ")", alt: "0")),
                KeySpec(.char(lower: "া", upper: "আ")),
                KeySpec(.char(lower: "ি", upper: "ই")),
                KeySpec(.char(lower: "ী", upper: "ঈ")),
                KeySpec(.char(lower: "ু", upper: "উ")),
                KeySpec(.char(lower: "ে", upper: "এ")),
                KeySpec(.char(lower: "ো", upper: "ও")),
            ],
            [
                KeySpec(.char(lower: "দ", upper: "ধ")),
                KeySpec(.char(lower: "ূ", upper: "ঊ")),
                KeySpec(.char(lower: "ী", upper: "ঈ")),
                KeySpec(.char(lower: "র", upper: "ড়")),
                KeySpec(.char(lower: "ট", upper: "ঠ")),
                KeySpec(.char(lower: "এ", upper: "ঐ")),
                KeySpec(.char(lower: "ু", upper: "উ")),
                KeySpec(.char(lower: "ি", upper: "ই")),
                KeySpec(.char(lower: "ও", upper: "ঔ")),
                KeySpec(.char(lower: "প", upper: "ফ")),
                KeySpec(.backspace, weight: 1.5, isFunction: true),
            ],
            [
                KeySpec(.char(lower: "া", upper: "অ")),
                KeySpec(.char(lower: "স", upper: "ষ")),
                KeySpec(.char(lower: "ড", upper: "ঢ")),
                KeySpec(.char(lower: "ত", upper: "থ")),
                KeySpec(.char(lower: "গ", upper: "ঘ")),
                KeySpec(.char(lower: "হ", upper: "ঃ")),
                KeySpec(.char(lower: "জ", upper: "ঝ")),
                KeySpec(.char(lower: "ক", upper: "খ")),
                KeySpec(.char(lower: "ল", upper: "ং")),
                KeySpec(.char(lower: "্", upper: "ঁ")),
                KeySpec(.special(title: "return", keyCode: 0x24, accent: true), weight: 1.85, isFunction: true),
            ],
            [
                KeySpec(.shift, weight: 1.45, isFunction: true),
                KeySpec(.char(lower: "য়", upper: "য")),
                KeySpec(.char(lower: "শ", upper: "ঢ়")),
                KeySpec(.char(lower: "চ", upper: "ছ")),
                KeySpec(.char(lower: "আ", upper: "ঋ")),
                KeySpec(.char(lower: "ব", upper: "ভ")),
                KeySpec(.char(lower: "ন", upper: "ণ")),
                KeySpec(.char(lower: "ম", upper: "ঙ")),
                KeySpec(.char(lower: ",", upper: "ঞ")),
                KeySpec(.char(lower: "।", upper: "?", alt: ".")),
                KeySpec(.shift, weight: 1.45, isFunction: true),
            ],
            [
                KeySpec(.switchPage(1), weight: 1.35, isFunction: true),
                KeySpec(.languageSwitch, weight: 1.30, isFunction: true),
                KeySpec(.char(lower: "ৈ", upper: "ৌ")),
                KeySpec(.space, weight: 4.9),
                KeySpec(.char(lower: "ৃ", upper: "ৎ")),
                KeySpec(.char(lower: "৳", upper: "—")),
                KeySpec(.dismiss, weight: 1.35, isFunction: true),
            ],
        ]
    }

    private static func numbersPage(banglaDigits: Bool) -> [[KeySpec]] {
        [
            [
                KeySpec(.special(title: "esc", keyCode: 0x35), weight: 1.05, isFunction: true),
                KeySpec(.special(title: "tab", keyCode: 0x30), weight: 1.05, isFunction: true),
                KeySpec(.char(lower: "1", upper: "1", keyCode: 0x12)),
                KeySpec(.char(lower: "2", upper: "2", keyCode: 0x13)),
                KeySpec(.char(lower: "3", upper: "3", keyCode: 0x14)),
                KeySpec(.char(lower: "4", upper: "4", keyCode: 0x15)),
                KeySpec(.char(lower: "5", upper: "5", keyCode: 0x17)),
                KeySpec(.char(lower: "6", upper: "6", keyCode: 0x16)),
                KeySpec(.char(lower: "7", upper: "7", keyCode: 0x1A)),
                KeySpec(.char(lower: "8", upper: "8", keyCode: 0x1C)),
                KeySpec(.char(lower: "9", upper: "9", keyCode: 0x19)),
                KeySpec(.char(lower: "0", upper: "0", keyCode: 0x1D)),
                KeySpec(.special(title: "←", keyCode: 0x7B, repeatable: true), weight: 0.9, isFunction: true),
                KeySpec(.special(title: "↑", keyCode: 0x7E, repeatable: true), weight: 0.9, isFunction: true),
                KeySpec(.special(title: "↓", keyCode: 0x7D, repeatable: true), weight: 0.9, isFunction: true),
                KeySpec(.special(title: "→", keyCode: 0x7C, repeatable: true), weight: 0.9, isFunction: true),
            ],
            [
                KeySpec(.char(lower: banglaDigits ? "১" : "1", upper: "1")),
                KeySpec(.char(lower: banglaDigits ? "২" : "2", upper: "2")),
                KeySpec(.char(lower: banglaDigits ? "৩" : "3", upper: "3")),
                KeySpec(.char(lower: banglaDigits ? "৪" : "4", upper: "4")),
                KeySpec(.char(lower: banglaDigits ? "৫" : "5", upper: "5")),
                KeySpec(.char(lower: banglaDigits ? "৬" : "6", upper: "6")),
                KeySpec(.char(lower: banglaDigits ? "৭" : "7", upper: "7")),
                KeySpec(.char(lower: banglaDigits ? "৮" : "8", upper: "8")),
                KeySpec(.char(lower: banglaDigits ? "৯" : "9", upper: "9")),
                KeySpec(.char(lower: banglaDigits ? "০" : "0", upper: "0")),
                KeySpec(.backspace, weight: 1.5, isFunction: true),
            ],
            [
                KeySpec(.char(lower: "@", upper: "@")),
                KeySpec(.char(lower: "#", upper: "#")),
                KeySpec(.char(lower: "৳", upper: "$")),
                KeySpec(.char(lower: "$", upper: "৳")),
                KeySpec(.char(lower: "%", upper: "%")),
                KeySpec(.char(lower: "&", upper: "&")),
                KeySpec(.char(lower: "-", upper: "-")),
                KeySpec(.char(lower: "+", upper: "+")),
                KeySpec(.char(lower: "(", upper: "(")),
                KeySpec(.char(lower: ")", upper: ")")),
                KeySpec(.special(title: "return", keyCode: 0x24, accent: true), weight: 1.85, isFunction: true),
            ],
            [
                KeySpec(.switchPage(2), weight: 1.5, isFunction: true),
                KeySpec(.char(lower: "*", upper: "*")),
                KeySpec(.char(lower: "\"", upper: "\"")),
                KeySpec(.char(lower: "'", upper: "'")),
                KeySpec(.char(lower: ":", upper: ":")),
                KeySpec(.char(lower: ";", upper: ";")),
                KeySpec(.char(lower: "!", upper: "!")),
                KeySpec(.char(lower: "?", upper: "?")),
                KeySpec(.char(lower: "_", upper: "_")),
                KeySpec(.char(lower: "=", upper: "=")),
                KeySpec(.switchPage(2), weight: 1.5, isFunction: true),
            ],
            [
                KeySpec(.switchPage(0), weight: 1.35, isFunction: true),
                KeySpec(.languageSwitch, weight: 1.30, isFunction: true),
                KeySpec(.commandToggle, weight: 1.05, isFunction: true),
                KeySpec(.space, weight: 4.9),
                KeySpec(.char(lower: ".", upper: ".")),
                KeySpec(.char(lower: ".com", upper: ".com")),
                KeySpec(.dismiss, weight: 1.35, isFunction: true),
            ],
        ]
    }

    private static func symbolsPage() -> [[KeySpec]] {
        [
            [
                KeySpec(.special(title: "esc", keyCode: 0x35), weight: 1.05, isFunction: true),
                KeySpec(.special(title: "tab", keyCode: 0x30), weight: 1.05, isFunction: true),
                KeySpec(.char(lower: "~", upper: "~")),
                KeySpec(.char(lower: "`", upper: "`")),
                KeySpec(.char(lower: "|", upper: "|")),
                KeySpec(.char(lower: "^", upper: "^")),
                KeySpec(.char(lower: "<", upper: "<")),
                KeySpec(.char(lower: ">", upper: ">")),
                KeySpec(.char(lower: "€", upper: "€")),
                KeySpec(.char(lower: "£", upper: "£")),
                KeySpec(.char(lower: "¥", upper: "¥")),
                KeySpec(.char(lower: "৳", upper: "৳")),
                KeySpec(.special(title: "←", keyCode: 0x7B, repeatable: true), weight: 0.9, isFunction: true),
                KeySpec(.special(title: "↑", keyCode: 0x7E, repeatable: true), weight: 0.9, isFunction: true),
                KeySpec(.special(title: "↓", keyCode: 0x7D, repeatable: true), weight: 0.9, isFunction: true),
                KeySpec(.special(title: "→", keyCode: 0x7C, repeatable: true), weight: 0.9, isFunction: true),
            ],
            [
                KeySpec(.char(lower: "[", upper: "[")),
                KeySpec(.char(lower: "]", upper: "]")),
                KeySpec(.char(lower: "{", upper: "{")),
                KeySpec(.char(lower: "}", upper: "}")),
                KeySpec(.char(lower: "#", upper: "#")),
                KeySpec(.char(lower: "%", upper: "%")),
                KeySpec(.char(lower: "^", upper: "^")),
                KeySpec(.char(lower: "*", upper: "*")),
                KeySpec(.char(lower: "+", upper: "+")),
                KeySpec(.char(lower: "=", upper: "=")),
                KeySpec(.backspace, weight: 1.5, isFunction: true),
            ],
            [
                KeySpec(.char(lower: "_", upper: "_")),
                KeySpec(.char(lower: "\\", upper: "\\")),
                KeySpec(.char(lower: "|", upper: "|")),
                KeySpec(.char(lower: "~", upper: "~")),
                KeySpec(.char(lower: "<", upper: "<")),
                KeySpec(.char(lower: ">", upper: ">")),
                KeySpec(.char(lower: "`", upper: "`")),
                KeySpec(.char(lower: "•", upper: "•")),
                KeySpec(.char(lower: "…", upper: "…")),
                KeySpec(.char(lower: "—", upper: "—")),
                KeySpec(.special(title: "return", keyCode: 0x24, accent: true), weight: 1.85, isFunction: true),
            ],
            [
                KeySpec(.switchPage(1), weight: 1.5, isFunction: true),
                KeySpec(.char(lower: ".", upper: ".")),
                KeySpec(.char(lower: ",", upper: ",")),
                KeySpec(.char(lower: "?", upper: "?")),
                KeySpec(.char(lower: "!", upper: "!")),
                KeySpec(.char(lower: "'", upper: "'")),
                KeySpec(.char(lower: "\"", upper: "\"")),
                KeySpec(.char(lower: ":", upper: ":")),
                KeySpec(.char(lower: ";", upper: ";")),
                KeySpec(.char(lower: "/", upper: "/")),
                KeySpec(.switchPage(1), weight: 1.5, isFunction: true),
            ],
            [
                KeySpec(.switchPage(0), weight: 1.35, isFunction: true),
                KeySpec(.languageSwitch, weight: 1.30, isFunction: true),
                KeySpec(.commandToggle, weight: 1.05, isFunction: true),
                KeySpec(.space, weight: 4.9),
                KeySpec(.char(lower: "।", upper: ".")),
                KeySpec(.char(lower: ".org", upper: ".org")),
                KeySpec(.dismiss, weight: 1.35, isFunction: true),
            ],
        ]
    }
}

// MARK: - Kernel Virtual Keyboard Client (ShengVkbdDevice, Zero-TCC HID Injection)

private final class VkbdHidClient {
    static let shared = VkbdHidClient()

    private let lock = NSLock()
    private var device: IOHIDDevice?
    private var lastOpenAttempt: TimeInterval = 0
    private var preferStrippedReportID: Bool = false

    private init() {}

    private func ioProp(_ service: io_registry_entry_t, _ key: String) -> Any? {
        IORegistryEntryCreateCFProperty(service, key as CFString, kCFAllocatorDefault, 0)?.takeRetainedValue()
    }

    private func sendPacket(_ dev: IOHIDDevice, packet: [UInt8], stripped: Bool) -> IOReturn {
        packet.withUnsafeBufferPointer { buf -> IOReturn in
            guard let base = buf.baseAddress else { return kIOReturnBadArgument }
            if stripped {
                guard buf.count > 1 else { return kIOReturnBadArgument }
                return IOHIDDeviceSetReport(dev, kIOHIDReportTypeFeature, CFIndex(7), base.advanced(by: 1), CFIndex(buf.count - 1))
            }
            return IOHIDDeviceSetReport(dev, kIOHIDReportTypeFeature, CFIndex(7), base, CFIndex(buf.count))
        }
    }

    private func sendFeatureLocked(_ dev: IOHIDDevice, packet: [UInt8]) -> IOReturn {
        var kr = sendPacket(dev, packet: packet, stripped: preferStrippedReportID)
        if kr != kIOReturnSuccess {
            let alt = !preferStrippedReportID
            let kr2 = sendPacket(dev, packet: packet, stripped: alt)
            if kr2 == kIOReturnSuccess {
                preferStrippedReportID = alt
                kr = kr2
            }
        }
        return kr
    }

    private func ensureOpenLocked() -> IOHIDDevice? {
        if let dev = device { return dev }
        let now = ProcessInfo.processInfo.systemUptime
        if now - lastOpenAttempt < 0.5 { return nil }
        lastOpenAttempt = now

        guard let match = IOServiceMatching("IOHIDDevice") else { return nil }
        var iterator: io_iterator_t = 0
        guard IOServiceGetMatchingServices(kIOMainPortDefault, match, &iterator) == KERN_SUCCESS else {
            return nil
        }
        defer { IOObjectRelease(iterator) }

        let probe: [UInt8] = [7, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0]
        while true {
            let service = IOIteratorNext(iterator)
            if service == 0 { break }
            defer { IOObjectRelease(service) }

            let isCtrlProp = (ioProp(service, "ShengVkbdCtrl") as? NSNumber)?.boolValue ?? false
            let vid = (ioProp(service, "VendorID") as? NSNumber)?.intValue ?? 0
            let pid = (ioProp(service, "ProductID") as? NSNumber)?.intValue ?? 0
            guard isCtrlProp || (vid == 0x27c6 && pid == 0x9969) else { continue }

            guard let dev = IOHIDDeviceCreate(kCFAllocatorDefault, service) else { continue }
            guard IOHIDDeviceOpen(dev, IOOptionBits(0)) == kIOReturnSuccess else { continue }

            if sendFeatureLocked(dev, packet: probe) == kIOReturnSuccess {
                device = dev
                return dev
            }
            IOHIDDeviceClose(dev, IOOptionBits(0))
        }
        return nil
    }

    var isAvailable: Bool {
        lock.lock()
        defer { lock.unlock() }
        return ensureOpenLocked() != nil
    }

    func sendKeyState(mods: UInt8, usage: UInt8) -> Bool {
        lock.lock()
        defer { lock.unlock() }
        guard let dev = ensureOpenLocked() else { return false }
        let pkt: [UInt8] = [7, 1, mods, usage, 0, 0, 0, 0, 0, 0, 0, 0]
        var kr = sendFeatureLocked(dev, packet: pkt)
        if kr != kIOReturnSuccess {
            IOHIDDeviceClose(dev, IOOptionBits(0))
            device = nil
            lastOpenAttempt = 0
            if let reopened = ensureOpenLocked() {
                kr = sendFeatureLocked(reopened, packet: pkt)
            }
        }
        return kr == kIOReturnSuccess
    }

    func releaseAll() {
        lock.lock()
        defer { lock.unlock() }
        guard let dev = device else { return }
        let pkt: [UInt8] = [7, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0]
        _ = sendFeatureLocked(dev, packet: pkt)
    }
}

// MARK: - Key Synthesis (Zero-TCC Kernel HID + Safe Unicode Paste Bridge)

private enum KeySynthesizer {
    static let syntheticMagic: Int64 = 0x544B4231 // "TKB1"
    static var lastInjectedUptime: TimeInterval = 0
    private static var pasteRestoreSeq: UInt64 = 0
    private static var savedClipboardBeforePaste: String?

    private static let modCtrl: UInt8 = 0x01
    private static let modShift: UInt8 = 0x02
    private static let modAlt: UInt8 = 0x04
    private static let modCmd: UInt8 = 0x08

    private static func hidMods(from flags: CGEventFlags) -> UInt8 {
        var m: UInt8 = 0
        if flags.contains(.maskControl) { m |= modCtrl }
        if flags.contains(.maskShift) { m |= modShift }
        if flags.contains(.maskAlternate) { m |= modAlt }
        if flags.contains(.maskCommand) { m |= modCmd }
        return m
    }

    private static func hidUsage(forCGKeyCode code: CGKeyCode) -> UInt8? {
        switch code {
        case 0x00: return 0x04 // a
        case 0x0B: return 0x05 // b
        case 0x08: return 0x06 // c
        case 0x02: return 0x07 // d
        case 0x0E: return 0x08 // e
        case 0x03: return 0x09 // f
        case 0x05: return 0x0A // g
        case 0x04: return 0x0B // h
        case 0x22: return 0x0C // i
        case 0x26: return 0x0D // j
        case 0x28: return 0x0E // k
        case 0x25: return 0x0F // l
        case 0x2E: return 0x10 // m
        case 0x2D: return 0x11 // n
        case 0x1F: return 0x12 // o
        case 0x23: return 0x13 // p
        case 0x0C: return 0x14 // q
        case 0x0F: return 0x15 // r
        case 0x01: return 0x16 // s
        case 0x11: return 0x17 // t
        case 0x20: return 0x18 // u
        case 0x09: return 0x19 // v
        case 0x0D: return 0x1A // w
        case 0x07: return 0x1B // x
        case 0x10: return 0x1C // y
        case 0x06: return 0x1D // z
        case 0x12: return 0x1E // 1
        case 0x13: return 0x1F // 2
        case 0x14: return 0x20 // 3
        case 0x15: return 0x21 // 4
        case 0x17: return 0x22 // 5
        case 0x16: return 0x23 // 6
        case 0x1A: return 0x24 // 7
        case 0x1C: return 0x25 // 8
        case 0x19: return 0x26 // 9
        case 0x1D: return 0x27 // 0
        case 0x24: return 0x28 // Return
        case 0x35: return 0x29 // Escape
        case 0x33: return 0x2A // Backspace
        case 0x30: return 0x2B // Tab
        case 0x31: return 0x2C // Space
        case 0x1B: return 0x2D // -
        case 0x18: return 0x2E // =
        case 0x21: return 0x2F // [
        case 0x1E: return 0x30 // ]
        case 0x2A: return 0x31 // backslash
        case 0x29: return 0x33 // ;
        case 0x27: return 0x34 // '
        case 0x32: return 0x35 // `
        case 0x2B: return 0x36 // ,
        case 0x2F: return 0x37 // .
        case 0x2C: return 0x38 // /
        case 0x75: return 0x4C // Forward Delete
        case 0x7C: return 0x4F // Right Arrow
        case 0x7B: return 0x50 // Left Arrow
        case 0x7D: return 0x51 // Down Arrow
        case 0x7E: return 0x52 // Up Arrow
        default: return nil
        }
    }

    private static func hidChord(forChar ch: Character) -> (usage: UInt8, mods: UInt8)? {
        guard let ascii = ch.asciiValue else { return nil }
        if ascii >= 97 && ascii <= 122 { // 'a'..'z'
            return (UInt8(0x04 + (ascii - 97)), 0)
        }
        if ascii >= 65 && ascii <= 90 { // 'A'..'Z'
            return (UInt8(0x04 + (ascii - 65)), modShift)
        }
        if ascii >= 49 && ascii <= 57 { // '1'..'9'
            return (UInt8(0x1E + (ascii - 49)), 0)
        }
        switch ch {
        case "0": return (0x27, 0)
        case "\n", "\r": return (0x28, 0)
        case "\t": return (0x2B, 0)
        case " ": return (0x2C, 0)
        case "!": return (0x1E, modShift)
        case "@": return (0x1F, modShift)
        case "#": return (0x20, modShift)
        case "$": return (0x21, modShift)
        case "%": return (0x22, modShift)
        case "^": return (0x23, modShift)
        case "&": return (0x24, modShift)
        case "*": return (0x25, modShift)
        case "(": return (0x26, modShift)
        case ")": return (0x27, modShift)
        case "-": return (0x2D, 0)
        case "_": return (0x2D, modShift)
        case "=": return (0x2E, 0)
        case "+": return (0x2E, modShift)
        case "[": return (0x2F, 0)
        case "{": return (0x2F, modShift)
        case "]": return (0x30, 0)
        case "}": return (0x30, modShift)
        case "\\": return (0x31, 0)
        case "|": return (0x31, modShift)
        case ";": return (0x33, 0)
        case ":": return (0x33, modShift)
        case "'": return (0x34, 0)
        case "\"": return (0x34, modShift)
        case "`": return (0x35, 0)
        case "~": return (0x35, modShift)
        case ",": return (0x36, 0)
        case "<": return (0x36, modShift)
        case ".": return (0x37, 0)
        case ">": return (0x37, modShift)
        case "/": return (0x38, 0)
        case "?": return (0x38, modShift)
        default: return nil
        }
    }

    @discardableResult
    private static func tapHid(usage: UInt8, mods: UInt8) -> Bool {
        lastInjectedUptime = ProcessInfo.processInfo.systemUptime
        if mods != 0 {
            guard VkbdHidClient.shared.sendKeyState(mods: mods, usage: 0) else { return false }
            usleep(4_000)
        }
        guard VkbdHidClient.shared.sendKeyState(mods: mods, usage: usage) else { return false }
        usleep(7_000)
        _ = VkbdHidClient.shared.sendKeyState(mods: 0, usage: 0)
        lastInjectedUptime = ProcessInfo.processInfo.systemUptime
        return true
    }

    /// Inserts arbitrary Unicode text (Bangla, Emoji, Writing Tools output) with ZERO Accessibility/TCC prompt
    /// by writing to NSPasteboard and sending Cmd+V via the kernel ShengVkbdDevice HID keyboard.
    @discardableResult
    static func pasteUnicode(_ text: String, restoreClipboard: Bool = true) -> Bool {
        guard !text.isEmpty else { return false }
        let pb = NSPasteboard.general
        ClipboardHistoryManager.shared.ignoreUntilUptime = ProcessInfo.processInfo.systemUptime + 0.90

        if restoreClipboard && savedClipboardBeforePaste == nil {
            savedClipboardBeforePaste = pb.string(forType: .string)
        }
        pasteRestoreSeq &+= 1
        let mySeq = pasteRestoreSeq

        pb.clearContents()
        pb.setString(text, forType: .string)
        usleep(12_000)

        let ok: Bool
        if VkbdHidClient.shared.isAvailable {
            ok = tapHid(usage: 0x19, mods: modCmd) // Cmd+V via kernel HID
        } else {
            sendKeyCode(0x09, flags: [.maskCommand])
            ok = true
        }

        if restoreClipboard {
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.55) {
                guard mySeq == pasteRestoreSeq else { return }
                if let prev = savedClipboardBeforePaste {
                    ClipboardHistoryManager.shared.ignoreUntilUptime = ProcessInfo.processInfo.systemUptime + 0.30
                    pb.clearContents()
                    pb.setString(prev, forType: .string)
                }
                savedClipboardBeforePaste = nil
            }
        } else {
            savedClipboardBeforePaste = nil
        }
        return ok
    }

    static func sendBackspaces(_ count: Int) {
        guard count > 0 else { return }
        for i in 0..<count {
            sendKeyCode(0x33)
            if i + 1 < count { usleep(4_000) }
        }
    }

    static func sendKeyCode(_ code: CGKeyCode, flags: CGEventFlags = []) {
        if let usage = hidUsage(forCGKeyCode: code),
           tapHid(usage: usage, mods: hidMods(from: flags)) {
            return
        }
        lastInjectedUptime = ProcessInfo.processInfo.systemUptime
        let source = CGEventSource(stateID: .hidSystemState)
        guard let down = CGEvent(keyboardEventSource: source, virtualKey: code, keyDown: true),
              let up = CGEvent(keyboardEventSource: source, virtualKey: code, keyDown: false) else {
            return
        }
        down.flags = flags
        up.flags = flags
        down.setIntegerValueField(.eventSourceUserData, value: syntheticMagic)
        up.setIntegerValueField(.eventSourceUserData, value: syntheticMagic)
        down.post(tap: .cghidEventTap)
        up.post(tap: .cghidEventTap)
    }

    static func sendText(_ text: String, keyCode: CGKeyCode?, commandHeld: Bool) {
        if commandHeld {
            if let code = keyCode {
                sendKeyCode(code, flags: [.maskCommand])
                return
            }
            if let first = text.first, let chord = hidChord(forChar: first),
               tapHid(usage: chord.usage, mods: modCmd) {
                return
            }
        }

        // Fast zero-TCC kernel HID path for ASCII characters and multi-char ASCII keys (.com, .org).
        var chords: [(UInt8, UInt8)] = []
        chords.reserveCapacity(text.count)
        var allAsciiMapped = !text.isEmpty
        for ch in text {
            if let c = hidChord(forChar: ch) {
                chords.append(c)
            } else {
                allAsciiMapped = false
                break
            }
        }
        if allAsciiMapped {
            var allSent = true
            for (idx, chord) in chords.enumerated() {
                if !tapHid(usage: chord.0, mods: chord.1) {
                    allSent = false
                    break
                }
                if idx + 1 < chords.count {
                    usleep(3_000)
                }
            }
            if allSent { return }
        }

        // Non-ASCII Unicode (Bangla, Emoji, ৳, €, —, etc.): use reliable zero-TCC paste bridge.
        if pasteUnicode(text, restoreClipboard: true) {
            return
        }

        let utf16 = Array(text.utf16)
        guard !utf16.isEmpty else { return }
        lastInjectedUptime = ProcessInfo.processInfo.systemUptime
        let vk = keyCode ?? 0
        let source = CGEventSource(stateID: .hidSystemState)
        guard let down = CGEvent(keyboardEventSource: source, virtualKey: vk, keyDown: true),
              let up = CGEvent(keyboardEventSource: source, virtualKey: vk, keyDown: false) else {
            return
        }
        down.setIntegerValueField(.eventSourceUserData, value: syntheticMagic)
        up.setIntegerValueField(.eventSourceUserData, value: syntheticMagic)
        down.keyboardSetUnicodeString(stringLength: utf16.count, unicodeString: utf16)
        up.keyboardSetUnicodeString(stringLength: utf16.count, unicodeString: utf16)
        down.post(tap: .cghidEventTap)
        up.post(tap: .cghidEventTap)
    }
}

// MARK: - Tablet Display Rotation (SkyLight SLSSetDisplayRotation + MonitorPanel Fallback)

private enum DisplayRotator {
    private typealias SLSRotationFn = @convention(c) (CGDirectDisplayID, UInt32) -> CGError

    static func builtinDisplayID() -> CGDirectDisplayID {
        var displays = [CGDirectDisplayID](repeating: 0, count: 8)
        var count: UInt32 = 0
        if CGGetOnlineDisplayList(8, &displays, &count) == .success {
            for i in 0..<Int(count) {
                if CGDisplayIsBuiltin(displays[i]) != 0 {
                    return displays[i]
                }
            }
        }
        return CGMainDisplayID()
    }

    static func currentRotation() -> Int {
        let raw = Int(CGDisplayRotation(builtinDisplayID()).rounded())
        let normalized = ((raw % 360) + 360) % 360
        switch normalized {
        case 45..<135: return 90
        case 135..<225: return 180
        case 225..<315: return 270
        default: return 0
        }
    }

    static func label(for degrees: Int) -> String {
        switch degrees {
        case 90: return "Portrait (90°)"
        case 180: return "Landscape Flipped (180°)"
        case 270: return "Portrait Flipped (270°)"
        default: return "Landscape (0°)"
        }
    }

    private static func findMode(width: Int, height: Int, hidpiOnly: Bool, display: CGDirectDisplayID) -> CGDisplayMode? {
        let opts = [kCGDisplayShowDuplicateLowResolutionModes as String: true] as CFDictionary
        guard let modes = CGDisplayCopyAllDisplayModes(display, opts) as? [CGDisplayMode] else { return nil }
        var best: CGDisplayMode?
        var bestAreaDiff = Int.max
        for m in modes {
            let mw = m.width
            let mh = m.height
            if mw != width || mh != height { continue }
            if hidpiOnly && m.pixelWidth != mw * 2 { continue }
            let areaDiff = abs(m.pixelWidth * m.pixelHeight - width * height * 4)
            if areaDiff < bestAreaDiff {
                bestAreaDiff = areaDiff
                best = m
            }
        }
        return best
    }

    private static func preserveHiDPISize(display: CGDirectDisplayID, prevW: Int, prevH: Int, targetDeg: Int) {
        let wasLandscape = prevW >= prevH
        let nowLandscape = (targetDeg % 180 == 0)
        let tw = (wasLandscape == nowLandscape) ? prevW : prevH
        let th = (wasLandscape == nowLandscape) ? prevH : prevW
        let cur = CGDisplayCopyDisplayMode(display)
        if cur?.width == tw && cur?.height == th { return }

        guard let mode = findMode(width: tw, height: th, hidpiOnly: true, display: display)
            ?? findMode(width: tw, height: th, hidpiOnly: false, display: display) else {
            return
        }
        var cfg: CGDisplayConfigRef?
        CGBeginDisplayConfiguration(&cfg)
        guard let cfg = cfg else { return }
        CGConfigureDisplayWithDisplayMode(cfg, display, mode, nil)
        _ = CGCompleteDisplayConfiguration(cfg, CGConfigureOption(rawValue: 1))
    }

    private static func applySkyLight(display: CGDirectDisplayID, deg: Int) -> Bool {
        guard let handle = dlopen("/System/Library/PrivateFrameworks/SkyLight.framework/SkyLight", RTLD_NOW),
              let sym = dlsym(handle, "SLSSetDisplayRotation") else {
            return false
        }
        let fn = unsafeBitCast(sym, to: SLSRotationFn.self)
        return fn(display, UInt32(deg)) == .success
    }

    private static func applyMonitorPanel(display: CGDirectDisplayID, deg: Int) -> Bool {
        _ = dlopen("/System/Library/PrivateFrameworks/MonitorPanel.framework/MonitorPanel", RTLD_NOW)
        guard let mgrCls = NSClassFromString("MPDisplayMgr") as? NSObject.Type else { return false }
        let mgr = mgrCls.init()
        guard let msgSendRaw = dlsym(UnsafeMutableRawPointer(bitPattern: -2), "objc_msgSend") else {
            return false
        }
        typealias MsgSendObjInt = @convention(c) (AnyObject, Selector, Int32) -> AnyObject?
        typealias MsgSendVoidInt = @convention(c) (AnyObject, Selector, Int32) -> Void
        typealias MsgSendObj = @convention(c) (AnyObject, Selector) -> AnyObject?
        let msgObjInt = unsafeBitCast(msgSendRaw, to: MsgSendObjInt.self)
        let msgVoidInt = unsafeBitCast(msgSendRaw, to: MsgSendVoidInt.self)
        let msgObj = unsafeBitCast(msgSendRaw, to: MsgSendObj.self)

        let selWithID = NSSelectorFromString("displayWithID:")
        var mp: AnyObject?
        if mgr.responds(to: selWithID) {
            mp = msgObjInt(mgr, selWithID, Int32(display))
        }
        if mp == nil, mgr.responds(to: NSSelectorFromString("mainDisplay")) {
            mp = msgObj(mgr, NSSelectorFromString("mainDisplay"))
        }
        guard let displayObj = mp else { return false }
        let selSet = NSSelectorFromString("setOrientation:")
        guard displayObj.responds(to: selSet) else { return false }
        msgVoidInt(displayObj, selSet, Int32(deg))
        return true
    }

    @discardableResult
    static func setRotation(_ degrees: Int) -> Bool {
        let target = ((degrees % 360) + 360) % 360
        guard target == 0 || target == 90 || target == 180 || target == 270 else { return false }
        if currentRotation() == target { return true }

        let display = builtinDisplayID()
        let curMode = CGDisplayCopyDisplayMode(display)
        let prevW = curMode.map { $0.width } ?? Int(CGDisplayBounds(display).width)
        let prevH = curMode.map { $0.height } ?? Int(CGDisplayBounds(display).height)

        var usedMonitorPanel = false
        var ok = applySkyLight(display: display, deg: target)
        if !ok {
            usedMonitorPanel = true
            ok = applyMonitorPanel(display: display, deg: target)
        }
        guard ok else { return false }

        usleep(150_000)
        let modeAfter = CGDisplayCopyDisplayMode(display)
        let pixelChanged = modeAfter.map { m in
            m.pixelWidth != (curMode?.pixelWidth ?? m.pixelWidth) ||
            m.pixelHeight != (curMode?.pixelHeight ?? m.pixelHeight)
        } ?? false
        if usedMonitorPanel || pixelChanged {
            preserveHiDPISize(display: display, prevW: prevW, prevH: prevH, targetDeg: target)
        }
        return true
    }
}

// MARK: - Hardware Accelerometer / QSH Auto-Rotate Sensor

private enum HardwareOrientationSensor {
    struct VkbdOrient {
        let degrees: Int
        let seq: Int
        let stage: Int
        let samples: Int
    }

    struct Sample {
        let stage: Int
        let enabled: Bool
        let deviceOrient: Int
        let ax: Int
        let ay: Int
        let az: Int
        let samples: Int
    }

    @discardableResult
    static func setStreamEnabled(_ enabled: Bool) -> Bool {
        var val: Int32 = enabled ? 1 : 0
        return sysctlbyname("kern.unixnu_orient_enable", nil, nil, &val, MemoryLayout<Int32>.size) == 0
    }

    private static func readIntProp(_ service: io_service_t, _ key: String) -> Int? {
        guard let cf = IORegistryEntryCreateCFProperty(service, key as CFString, kCFAllocatorDefault, 0) else {
            return nil
        }
        return (cf.takeRetainedValue() as? NSNumber)?.intValue
    }

    static func readVkbdOrient() -> VkbdOrient? {
        guard let match = IOServiceMatching("ShengVkbdDevice") else { return nil }
        var it: io_iterator_t = 0
        guard IOServiceGetMatchingServices(kIOMainPortDefault, match, &it) == KERN_SUCCESS else { return nil }
        defer { IOObjectRelease(it) }
        while true {
            let entry = IOIteratorNext(it)
            if entry == 0 { break }
            defer { IOObjectRelease(entry) }
            if let degRaw = readIntProp(entry, "ShengOrient") {
                let deg = ((degRaw % 360) + 360) % 360
                let seq = readIntProp(entry, "ShengOrientSeq") ?? deg
                let stage = readIntProp(entry, "ShengOrientStage") ?? 41
                let samples = readIntProp(entry, "ShengOrientSamples") ?? 1
                return VkbdOrient(degrees: deg, seq: seq, stage: stage, samples: samples)
            }
            if let stage = readIntProp(entry, "ShengOrientStage") {
                let samples = readIntProp(entry, "ShengOrientSamples") ?? 0
                return VkbdOrient(degrees: -1, seq: -1, stage: stage, samples: samples)
            }
        }
        return nil
    }

    static func readSample() -> Sample? {
        var len: Int = 0
        guard sysctlbyname("kern.unixnu_orient", nil, &len, nil, 0) == 0, len > 1, len <= 512 else {
            return nil
        }
        var buf = [CChar](repeating: 0, count: len)
        var outLen = len
        guard sysctlbyname("kern.unixnu_orient", &buf, &outLen, nil, 0) == 0 else { return nil }
        let text = String(cString: buf)
        var kv: [String: Int] = [:]
        for token in text.split(whereSeparator: { $0 == " " || $0 == "\n" || $0 == "\r" }) {
            let parts = token.split(separator: "=", maxSplits: 1)
            if parts.count == 2, let v = Int(parts[1]) {
                kv[String(parts[0])] = v
            }
        }
        guard let st = kv["st"] else { return nil }
        return Sample(
            stage: st,
            enabled: (kv["en"] ?? 0) != 0,
            deviceOrient: kv["do"] ?? -1,
            ax: kv["ax"] ?? 0,
            ay: kv["ay"] ?? 0,
            az: kv["az"] ?? 0,
            samples: kv["smp"] ?? 0
        )
    }

    static func targetRotation(from sample: Sample) -> Int? {
        switch sample.deviceOrient {
        case 0: return 0
        case 1: return 90
        case 2: return 180
        case 3: return 270
        default: break
        }
        guard sample.samples > 0 else { return nil }
        let ax = sample.ax
        let ay = sample.ay
        let az = sample.az
        let absX = abs(ax)
        let absY = abs(ay)
        let absZ = abs(az)
        if absZ > 8042 { return nil }
        let primaryThreshold = 5800
        let dominanceMargin = 1800
        if absY >= primaryThreshold && absY > absX + dominanceMargin {
            return ay >= 0 ? 90 : 270
        }
        if absX >= primaryThreshold && absX > absY + dominanceMargin {
            return ax >= 0 ? 0 : 180
        }
        return nil
    }
}

// MARK: - Zero-TCC Floating Edge Keyboard Pill

private final class EdgePillView: NSView {
    var onTap: (() -> Void)?
    var onDragDelta: ((NSPoint) -> Void)?
    private var startScreen: NSPoint?
    private var dragged = false

    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }

    override func draw(_ dirtyRect: NSRect) {
        super.draw(dirtyRect)
        let dark = effectiveAppearance.bestMatch(from: [.darkAqua, .aqua]) == .darkAqua
        let rect = bounds.insetBy(dx: 1, dy: 1)
        let path = NSBezierPath(roundedRect: rect, xRadius: rect.height * 0.5, yRadius: rect.height * 0.5)
        (dark ? NSColor(white: 0.18, alpha: 0.86) : NSColor(white: 0.96, alpha: 0.90)).setFill()
        path.fill()
        NSColor.labelColor.withAlphaComponent(dark ? 0.28 : 0.18).setStroke()
        path.lineWidth = 1.0
        path.stroke()

        let attrs: [NSAttributedString.Key: Any] = [
            .font: NSFont.systemFont(ofSize: 16, weight: .medium),
            .foregroundColor: dark ? NSColor.white : NSColor.labelColor,
        ]
        let label = "⌨" as NSString
        let sz = label.size(withAttributes: attrs)
        label.draw(at: NSPoint(x: (bounds.width - sz.width) * 0.5, y: (bounds.height - sz.height) * 0.5 + 0.5), withAttributes: attrs)
    }

    override func mouseDown(with event: NSEvent) {
        startScreen = NSEvent.mouseLocation
        dragged = false
    }

    override func mouseDragged(with event: NSEvent) {
        guard let prev = startScreen else { return }
        let cur = NSEvent.mouseLocation
        let dx = cur.x - prev.x
        let dy = cur.y - prev.y
        if abs(dx) > 3 || abs(dy) > 3 { dragged = true }
        startScreen = cur
        onDragDelta?(NSPoint(x: dx, y: dy))
    }

    override func mouseUp(with event: NSEvent) {
        let wasDrag = dragged
        startScreen = nil
        dragged = false
        if !wasDrag {
            onTap?()
        }
    }
}

private final class KeyboardEdgeCapsulePanel: NSPanel {
    override var canBecomeKey: Bool { false }
    override var canBecomeMain: Bool { false }

    init(frame: NSRect) {
        super.init(
            contentRect: frame,
            styleMask: [.nonactivatingPanel, .borderless],
            backing: .buffered,
            defer: false
        )
        isFloatingPanel = true
        becomesKeyOnlyIfNeeded = true
        hidesOnDeactivate = false
        level = .statusBar
        collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary, .ignoresCycle]
        isOpaque = false
        backgroundColor = .clear
        hasShadow = true
        isMovable = false
        ignoresMouseEvents = false
    }
}

// MARK: - Accessibility, Zero-TCC Cursor & Physical Keyboard Inspection

private enum SystemInspector {
    private static let editableRoles: Set<String> = [
        "AXTextField",
        "AXTextArea",
        "AXSearchField",
        "AXComboBox",
    ]

    private static let iBeamTiff: Data? = NSCursor.iBeam.image.tiffRepresentation
    private static let verticalIBeamTiff: Data? = NSCursor.iBeamCursorForVerticalLayout.image.tiffRepresentation

    static func isAccessibilityTrusted(prompt: Bool) -> Bool {
        if prompt {
            let options = ["AXTrustedCheckOptionPrompt": true] as CFDictionary
            return AXIsProcessTrustedWithOptions(options)
        }
        return AXIsProcessTrusted()
    }

    static func isIBeamCursorActive() -> Bool {
        guard let cur = NSCursor.currentSystem else { return false }
        if cur === NSCursor.iBeam || cur === NSCursor.iBeamCursorForVerticalLayout {
            return true
        }
        guard let tiff = cur.image.tiffRepresentation else { return false }
        if let ref = iBeamTiff, tiff == ref { return true }
        if let vref = verticalIBeamTiff, tiff == vref { return true }
        return false
    }

    private static func ioProperty(_ service: io_registry_entry_t, _ key: String) -> Any? {
        IORegistryEntryCreateCFProperty(service, key as CFString, kCFAllocatorDefault, 0)?.takeRetainedValue()
    }

    private static func isKeyboardUsageDevice(_ service: io_registry_entry_t) -> Bool {
        if let page = ioProperty(service, "PrimaryUsagePage") as? NSNumber,
           let usage = ioProperty(service, "PrimaryUsage") as? NSNumber,
           page.intValue == 1 && usage.intValue == 6 {
            return true
        }
        if let pairs = ioProperty(service, "DeviceUsagePairs") as? [[String: Any]] {
            for pair in pairs {
                let page = (pair["DeviceUsagePage"] as? NSNumber)?.intValue ?? 0
                let usage = (pair["DeviceUsage"] as? NSNumber)?.intValue ?? 0
                if page == 1 && usage == 6 {
                    return true
                }
            }
        }
        return false
    }

    static func isPhysicalKeyboardAttached() -> Bool {
        if let coverMatch = IOServiceMatching("ShengKeyboardCover") {
            let cover = IOServiceGetMatchingService(kIOMainPortDefault, coverMatch)
            if cover != 0 {
                let attached = (ioProperty(cover, "ShengCoverAttached") as? NSNumber)?.boolValue ?? false
                IOObjectRelease(cover)
                if attached { return true }
            }
        }

        guard let hidMatch = IOServiceMatching("IOHIDDevice") else { return false }
        var iterator: io_iterator_t = 0
        guard IOServiceGetMatchingServices(kIOMainPortDefault, hidMatch, &iterator) == KERN_SUCCESS else {
            return false
        }
        defer { IOObjectRelease(iterator) }

        while true {
            let service = IOIteratorNext(iterator)
            if service == 0 { break }
            defer { IOObjectRelease(service) }

            if IOObjectConformsTo(service, "NativeHidInput") != 0 { continue }
            if IOObjectConformsTo(service, "ShengTrackpadCover") != 0 { continue }
            if IOObjectConformsTo(service, "ShengKeyboardCover") != 0 { continue }
            if IOObjectConformsTo(service, "ShengVkbdDevice") != 0 { continue }
            if (ioProperty(service, "ShengVkbdKbd") as? NSNumber)?.boolValue == true { continue }
            if (ioProperty(service, "ShengVkbdCtrl") as? NSNumber)?.boolValue == true { continue }

            guard isKeyboardUsageDevice(service) else { continue }

            let transport = (ioProperty(service, "Transport") as? String ?? "").lowercased()
            if transport.contains("virtual") || transport.contains("fifo") { continue }

            let vendorID = (ioProperty(service, "VendorID") as? NSNumber)?.intValue ?? 0
            let productID = (ioProperty(service, "ProductID") as? NSNumber)?.intValue ?? 0
            if vendorID == 0x2717 { continue }
            if vendorID == 0x0627 && productID == 0x0001 { continue }
            if vendorID == 0x27c6 && productID == 0x9969 { continue }

            let product = (ioProperty(service, "Product") as? String ?? "").lowercased()
            if product.contains("focus pen") || product.contains("stylus") ||
               product.contains("m80p") || product.contains("touchkeyboard") ||
               product.contains("sheng virtual") || product.contains("sheng keyboard") ||
               product.contains("virtual") || product.contains("karabiner") {
                continue
            }

            return true
        }
        return false
    }

    private static func copyAttribute(_ element: AXUIElement, _ name: String) -> CFTypeRef? {
        var value: CFTypeRef?
        guard AXUIElementCopyAttributeValue(element, name as CFString, &value) == .success else { return nil }
        return value
    }

    private static func isAttributeSettable(_ element: AXUIElement, _ name: String) -> Bool {
        var settable: DarwinBoolean = false
        guard AXUIElementIsAttributeSettable(element, name as CFString, &settable) == .success else { return false }
        return settable.boolValue
    }

    static func isEditableTextFocused() -> Bool {
        guard AXIsProcessTrusted() else { return false }
        let systemWide = AXUIElementCreateSystemWide()
        guard let rawFocused = copyAttribute(systemWide, "AXFocusedUIElement"),
              CFGetTypeID(rawFocused) == AXUIElementGetTypeID() else { return false }
        let element = rawFocused as! AXUIElement

        if let enabled = copyAttribute(element, "AXEnabled") as? NSNumber, !enabled.boolValue {
            return false
        }

        let role = copyAttribute(element, "AXRole") as? String ?? ""
        let subrole = copyAttribute(element, "AXSubrole") as? String ?? ""

        if let editable = copyAttribute(element, "AXEditable") as? NSNumber {
            if editable.boolValue { return true }
            if editableRoles.contains(role) { return false }
        }

        if editableRoles.contains(role) || subrole == "AXSearchField" {
            return true
        }

        if role == "AXWebArea" || role == "AXGroup" || role == "AXGenericElement" || role == "AXStaticText" {
            if isAttributeSettable(element, "AXValue") {
                return true
            }
            if isAttributeSettable(element, "AXSelectedTextRange"),
               copyAttribute(element, "AXInsertionPointLineNumber") != nil {
                return true
            }
        }
        return false
    }
}

// MARK: - Writing Tools Engine v2 (Fixed Zero-TCC Capture, NSSpellChecker & Multi-Mode Rewriter)

private enum WritingToolMode: String, CaseIterable {
    case proofread = "Proofread"
    case rewrite = "Rewrite"
    case friendly = "Friendly"
    case professional = "Pro"
    case concise = "Concise"
    case bullets = "Bullets"
    case caseCycle = "Aa"
}

private enum WritingToolsEngine {
    private static let spellTag: Int = NSSpellChecker.uniqueSpellDocumentTag()

    private static func replaceRegex(_ text: String, _ pattern: String, _ replacement: String) -> String {
        guard let regex = try? NSRegularExpression(pattern: pattern, options: [.caseInsensitive]) else { return text }
        let range = NSRange(text.startIndex..., in: text)
        return regex.stringByReplacingMatches(in: text, options: [], range: range, withTemplate: replacement)
    }

    /// Uses macOS built-in offline NSSpellChecker to fix misspelled English words automatically.
    static func spellCorrect(_ input: String) -> String {
        let checker = NSSpellChecker.shared
        var text = input
        var searchLoc = 0
        var guardLoops = 0

        while guardLoops < 48 {
            guardLoops += 1
            let ns = text as NSString
            if searchLoc >= ns.length { break }
            let miss = checker.checkSpelling(
                of: text,
                startingAt: searchLoc,
                language: "en_US",
                wrap: false,
                inSpellDocumentWithTag: spellTag,
                wordCount: nil
            )
            if miss.location == NSNotFound || miss.location < searchLoc { break }
            let word = ns.substring(with: miss)
            // Skip non-Latin words (e.g. Bangla), URLs, or ALL-CAPS acronyms.
            let isLatinWord = word.unicodeScalars.allSatisfy { CharacterSet.letters.contains($0) && $0.isASCII }
            if !isLatinWord || (word.count >= 2 && word == word.uppercased()) {
                searchLoc = miss.location + miss.length
                continue
            }
            if let fix = checker.correction(forWordRange: miss, in: text, language: "en_US", inSpellDocumentWithTag: spellTag),
               !fix.isEmpty, fix != word {
                text = ns.replacingCharacters(in: miss, with: fix)
                searchLoc = miss.location + (fix as NSString).length
            } else {
                searchLoc = miss.location + miss.length
            }
        }
        return text
    }

    static func proofreadLocally(_ input: String) -> String {
        var s = input.trimmingCharacters(in: .whitespaces)
        if s.isEmpty { return input }
        while s.contains("  ") {
            s = s.replacingOccurrences(of: "  ", with: " ")
        }
        for punct in [".", ",", "!", "?", ";", ":"] {
            s = s.replacingOccurrences(of: " " + punct, with: punct)
        }

        let fixes: [(String, String)] = [
            ("\\bi\\b", "I"),
            ("\\bim\\b", "I'm"),
            ("\\bive\\b", "I've"),
            ("\\bill\\b", "I'll"),
            ("\\bdont\\b", "don't"),
            ("\\bcant\\b", "can't"),
            ("\\bwont\\b", "won't"),
            ("\\bdidnt\\b", "didn't"),
            ("\\bisnt\\b", "isn't"),
            ("\\barent\\b", "aren't"),
            ("\\bwasnt\\b", "wasn't"),
            ("\\bwerent\\b", "weren't"),
            ("\\bhasnt\\b", "hasn't"),
            ("\\bhavent\\b", "haven't"),
            ("\\bshouldnt\\b", "shouldn't"),
            ("\\bwouldnt\\b", "wouldn't"),
            ("\\bcouldnt\\b", "couldn't"),
            ("\\bthats\\b", "that's"),
            ("\\bwhats\\b", "what's"),
            ("\\byoure\\b", "you're"),
            ("\\btheyre\\b", "they're"),
            ("\\bweve\\b", "we've"),
            ("\\btheres\\b", "there's"),
            ("\\bheres\\b", "here's"),
            ("\\blets\\b", "let's"),
            ("\\bteh\\b", "the"),
            ("\\brecieve\\b", "receive"),
            ("\\bseperate\\b", "separate"),
            ("\\boccured\\b", "occurred"),
            ("\\bdefinately\\b", "definitely"),
        ]
        for (pat, rep) in fixes {
            s = replaceRegex(s, pat, rep)
        }
        s = spellCorrect(s)

        // Sentence-start capitalization
        var out = ""
        var capitalizeNext = true
        for ch in s {
            if capitalizeNext && ch.isLetter {
                out.append(contentsOf: String(ch).uppercased())
                capitalizeNext = false
            } else {
                out.append(ch)
                if ch == "." || ch == "!" || ch == "?" || ch == "\n" {
                    capitalizeNext = true
                } else if !ch.isWhitespace {
                    capitalizeNext = false
                }
            }
        }
        return out
    }

    static func transform(_ input: String, mode: WritingToolMode) -> String {
        let trimmed = input.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else { return input }

        switch mode {
        case .proofread:
            return proofreadLocally(trimmed)

        case .rewrite:
            var s = proofreadLocally(trimmed)
            let clarityUpgrades: [(String, String)] = [
                ("\\ba lot of\\b", "many"),
                ("\\bmake sure\\b", "ensure"),
                ("\\bfind out\\b", "discover"),
                ("\\bget in touch\\b", "reach out"),
                ("\\bright now\\b", "currently"),
                ("\\bkind of\\b", "somewhat"),
                ("\\bsort of\\b", "rather"),
                ("\\bvery good\\b", "excellent"),
                ("\\bvery bad\\b", "poor"),
                ("\\bvery big\\b", "significant"),
                ("\\bvery fast\\b", "rapid"),
                ("\\bneed to\\b", "should"),
                ("\\bhelp me to\\b", "help me"),
                ("\\bthanks a lot\\b", "thank you very much"),
                ("\\bplease let me know if\\b", "let me know if"),
            ]
            for (pat, rep) in clarityUpgrades {
                s = replaceRegex(s, pat, rep)
            }
            if let last = s.last, last.isLetter || last.isNumber {
                s.append(".")
            }
            return proofreadLocally(s)

        case .friendly:
            var s = proofreadLocally(trimmed)
            let warmups: [(String, String)] = [
                ("^send me\\b", "Could you please send me"),
                ("^fix this\\b", "Could you help fix this"),
                ("^check this\\b", "Could you take a quick look at this"),
                ("^do this\\b", "Could you please handle this"),
                ("\\bthank you\\b", "thanks so much"),
            ]
            for (pat, rep) in warmups {
                s = replaceRegex(s, pat, rep)
            }
            if let last = s.last {
                if last == "." {
                    s.removeLast()
                    s.append("!")
                } else if last.isLetter || last.isNumber {
                    s.append("!")
                }
            }
            return proofreadLocally(s)

        case .professional:
            var s = trimmed
            let formal: [(String, String)] = [
                ("\\bu\\b", "you"),
                ("\\bur\\b", "your"),
                ("\\bpls\\b", "please"),
                ("\\bplz\\b", "please"),
                ("\\bthx\\b", "thank you"),
                ("\\bty\\b", "thank you"),
                ("\\bbtw\\b", "by the way"),
                ("\\basap\\b", "as soon as possible"),
                ("\\bfyi\\b", "for your information"),
                ("\\bidk\\b", "I am not certain"),
                ("\\bwanna\\b", "would like to"),
                ("\\bgonna\\b", "going to"),
                ("\\bgotta\\b", "need to"),
                ("\\bkinda\\b", "somewhat"),
                ("^hey\\b", "Hello"),
                ("^hi there\\b", "Hello"),
                ("\\bcan't\\b", "cannot"),
                ("\\bdon't\\b", "do not"),
                ("\\bwon't\\b", "will not"),
                ("\\bi'm\\b", "I am"),
                ("\\bok\\b", "understood"),
            ]
            for (pat, rep) in formal {
                s = replaceRegex(s, pat, rep)
            }
            s = proofreadLocally(s)
            if let last = s.last, last == "!" {
                s.removeLast()
                s.append(".")
            } else if let last = s.last, last.isLetter || last.isNumber {
                s.append(".")
            }
            return s

        case .concise:
            var s = trimmed
            let trims: [(String, String)] = [
                ("\\bin order to\\b", "to"),
                ("\\bdue to the fact that\\b", "because"),
                ("\\bat this point in time\\b", "now"),
                ("\\bfor the purpose of\\b", "for"),
                ("\\bin my opinion,?\\s*", ""),
                ("\\bi just wanted to say that\\s+", ""),
                ("\\bjust wanted to\\s+", ""),
                ("\\bactually\\s+", ""),
                ("\\bbasically\\s+", ""),
                ("\\bliterally\\s+", ""),
                ("\\breally\\s+", ""),
                ("\\bvery\\s+", ""),
                ("\\bthat being said,?\\s*", ""),
            ]
            for (pat, rep) in trims {
                s = replaceRegex(s, pat, rep)
            }
            return proofreadLocally(s)

        case .bullets:
            let normalized = proofreadLocally(trimmed)
            let rawParts: [String]
            if normalized.contains("\n") {
                rawParts = normalized.components(separatedBy: .newlines)
            } else {
                rawParts = normalized
                    .replacingOccurrences(of: ". ", with: ".\n")
                    .replacingOccurrences(of: "! ", with: "!\n")
                    .replacingOccurrences(of: "? ", with: "?\n")
                    .replacingOccurrences(of: "; ", with: "\n")
                    .components(separatedBy: .newlines)
            }
            let items = rawParts
                .map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
                .filter { !$0.isEmpty }
                .map { item -> String in
                    if item.hasPrefix("• ") || item.hasPrefix("- ") { return item }
                    return "• " + item
                }
            return items.isEmpty ? normalized : items.joined(separator: "\n")

        case .caseCycle:
            if trimmed == trimmed.lowercased() {
                return proofreadLocally(trimmed)
            } else if trimmed == trimmed.uppercased() {
                return trimmed.lowercased()
            } else if trimmed == trimmed.localizedCapitalized {
                return trimmed.uppercased()
            } else {
                return trimmed.localizedCapitalized
            }
        }
    }

    /// Reliably grabs selected text (or full field via Cmd+A -> Cmd+C) with polling up to 320 ms.
    static func captureFocusedText(completion: @escaping (String?, Bool) -> Void) {
        let pb = NSPasteboard.general
        let savedText = pb.string(forType: .string)
        let beforeCount = pb.changeCount
        ClipboardHistoryManager.shared.ignoreUntilUptime = ProcessInfo.processInfo.systemUptime + 1.2

        func pollPasteboard(since count: Int, attemptsLeft: Int, done: @escaping (String?) -> Void) {
            if pb.changeCount != count, let str = pb.string(forType: .string), !str.isEmpty {
                done(str)
                return
            }
            if attemptsLeft <= 0 {
                done(nil)
                return
            }
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.03) {
                pollPasteboard(since: count, attemptsLeft: attemptsLeft - 1, done: done)
            }
        }

        // Step 1: Try Cmd+C on current selection
        KeySynthesizer.sendKeyCode(0x08, flags: [.maskCommand])
        pollPasteboard(since: beforeCount, attemptsLeft: 9) { grabbed in
            if let text = grabbed {
                completion(text, false)
                return
            }
            // Step 2: Select All (Cmd+A), wait 90 ms, then Cmd+C
            let count2 = pb.changeCount
            KeySynthesizer.sendKeyCode(0x00, flags: [.maskCommand])
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.09) {
                KeySynthesizer.sendKeyCode(0x08, flags: [.maskCommand])
                pollPasteboard(since: count2, attemptsLeft: 10) { allText in
                    if let text = allText {
                        completion(text, true)
                    } else if let prev = savedText, !prev.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
                        // Fall back to existing clipboard text so Writing Tools always works even if no field was focused.
                        completion(prev, false)
                    } else {
                        completion(nil, false)
                    }
                }
            }
        }
    }
}

// MARK: - Gboard Emoji Picker Drawer

private final class EmojiDrawerView: NSView {
    var onSelectEmoji: ((String) -> Void)?
    var onClose: (() -> Void)?

    private struct Category {
        let icon: String
        let emojis: [String]
    }

    private var recentEmojis: [String] = ["😀", "😂", "❤️", "👍", "🙏", "🔥", "🎉", "😊", "🇧🇩", "✨", "😎", "😍"]
    private var selectedCategory: Int = 1

    private static let baseCategories: [Category] = [
        Category(icon: "🕒", emojis: []),
        Category(icon: "😀", emojis: [
            "😀", "😃", "😄", "😁", "😆", "😅", "😂", "🤣", "😊", "😇", "🙂", "😉",
            "😍", "🥰", "😘", "😋", "😎", "🤩", "🥳", "🤔", "🤗", "😴", "😭", "😤",
            "😡", "😱", "🤯", "🥺", "😬", "🤝", "🫡", "🫶",
        ]),
        Category(icon: "👍", emojis: [
            "👍", "👎", "👏", "🙌", "🙏", "🤝", "✌️", "🤞", "👌", "🤌", "💪", "👋",
            "✍️", "☝️", "👆", "👇", "👈", "👉", "🫶", "🤲", "🫡", "👀", "🧠", "🗣️",
        ]),
        Category(icon: "❤️", emojis: [
            "❤️", "🧡", "💛", "💚", "💙", "💜", "🖤", "🤍", "💖", "💝", "💘", "💕",
            "✨", "🌟", "💫", "🔥", "🎉", "🎊", "🏆", "🎯", "💯", "✅", "❌", "⚡",
        ]),
        Category(icon: "🍔", emojis: [
            "☕", "🍵", "🧋", "🍔", "🍕", "🍟", "🍗", "🍛", "🍚", "🍜", "🍰", "🎂",
            "🍫", "🍎", "🥭", "🍌", "🍇", "🍉", "🍓", "🥗", "🥪", "🍩", "🍪", "🥤",
        ]),
        Category(icon: "🌍", emojis: [
            "🇧🇩", "🌍", "🌙", "☀️", "⭐", "🌧️", "🌈", "🌸", "🌹", "🌿", "🐱", "🐶",
            "🦁", "🦋", "✈️", "🚗", "🏠", "🕌", "📱", "💻", "⌨️", "📷", "🎧", "🔋",
        ]),
        Category(icon: "📌", emojis: [
            "📌", "📎", "📝", "📅", "⏰", "🔔", "🔒", "🔑", "💡", "📢", "⚠️", "❓",
            "❗", "➡️", "⬅️", "⬆️", "⬇️", "🔄", "➕", "➖", "✔️", "™️", "©️", "®️",
        ]),
    ]

    private var tabButtons: [ToolbarIconButton] = []
    private var emojiButtons: [ToolbarIconButton] = []
    private let backBtn = ToolbarIconButton(title: "ABC", isAccent: true)
    private let scrollGrid = NSView(frame: .zero)

    override init(frame frameRect: NSRect) {
        super.init(frame: frameRect)
        backBtn.onTap = { [weak self] in self?.onClose?() }
        addSubview(backBtn)
        addSubview(scrollGrid)

        for (idx, cat) in Self.baseCategories.enumerated() {
            let btn = ToolbarIconButton(title: cat.icon)
            btn.onTap = { [weak self] in
                self?.selectedCategory = idx
                self?.rebuildGrid()
            }
            addSubview(btn)
            tabButtons.append(btn)
        }
        rebuildGrid()
    }

    required init?(coder: NSCoder) { nil }
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }

    private func currentEmojis() -> [String] {
        if selectedCategory == 0 { return recentEmojis }
        return Self.baseCategories[selectedCategory].emojis
    }

    private func recordRecent(_ emoji: String) {
        recentEmojis.removeAll { $0 == emoji }
        recentEmojis.insert(emoji, at: 0)
        if recentEmojis.count > 24 { recentEmojis = Array(recentEmojis.prefix(24)) }
    }

    func rebuildGrid() {
        for (idx, btn) in tabButtons.enumerated() {
            btn.isActive = (idx == selectedCategory)
        }
        emojiButtons.forEach { $0.removeFromSuperview() }
        emojiButtons.removeAll()

        for emoji in currentEmojis() {
            let btn = ToolbarIconButton(title: emoji)
            btn.onTap = { [weak self] in
                self?.recordRecent(emoji)
                self?.onSelectEmoji?(emoji)
            }
            scrollGrid.addSubview(btn)
            emojiButtons.append(btn)
        }
        layoutAll()
    }

    override func layout() {
        super.layout()
        layoutAll()
    }

    private func layoutAll() {
        let tabH: CGFloat = 30
        let gap: CGFloat = 5
        backBtn.frame = NSRect(x: 0, y: 0, width: 58, height: tabH)
        let tabAreaW = max(100, bounds.width - 64)
        let tabW = (tabAreaW - gap * CGFloat(tabButtons.count - 1)) / CGFloat(tabButtons.count)
        var tx: CGFloat = 64
        for btn in tabButtons {
            btn.frame = NSRect(x: tx, y: 0, width: tabW, height: tabH)
            tx += tabW + gap
        }

        let gridH = max(40, bounds.height - tabH - 8)
        scrollGrid.frame = NSRect(x: 0, y: tabH + 8, width: bounds.width, height: gridH)

        let cols = bounds.width < 520 ? 6 : 8
        let rows = max(1, Int(ceil(Double(emojiButtons.count) / Double(cols))))
        let visibleRows = min(rows, 4)
        let cellW = (scrollGrid.bounds.width - gap * CGFloat(cols - 1)) / CGFloat(cols)
        let cellH = (scrollGrid.bounds.height - gap * CGFloat(visibleRows - 1)) / CGFloat(visibleRows)

        for (idx, btn) in emojiButtons.enumerated() {
            let r = idx / cols
            let c = idx % cols
            if r >= visibleRows {
                btn.isHidden = true
                continue
            }
            btn.isHidden = false
            let x = CGFloat(c) * (cellW + gap)
            let y = scrollGrid.bounds.height - CGFloat(r + 1) * cellH - CGFloat(r) * gap
            btn.frame = NSRect(x: x, y: y, width: cellW, height: cellH)
        }
    }
}

// MARK: - Gboard Clipboard Manager Drawer

private final class ClipboardDrawerView: NSView {
    var onPasteText: ((String) -> Void)?
    var onClose: (() -> Void)?

    private let headerLabel = NSTextField(labelWithString: "Clipboard History (Tap to Paste)")
    private let clearBtn = ToolbarIconButton(title: "Clear")
    private let backBtn = ToolbarIconButton(title: "ABC", isAccent: true)
    private let listContainer = NSView(frame: .zero)
    private var rowViews: [(NSView, ToolbarIconButton, ToolbarIconButton)] = []

    override init(frame frameRect: NSRect) {
        super.init(frame: frameRect)
        headerLabel.font = NSFont.systemFont(ofSize: 12.5, weight: .semibold)
        headerLabel.textColor = .secondaryLabelColor
        addSubview(headerLabel)

        clearBtn.onTap = { [weak self] in
            ClipboardHistoryManager.shared.clearUnpinned()
            self?.reload()
        }
        backBtn.onTap = { [weak self] in self?.onClose?() }
        addSubview(clearBtn)
        addSubview(backBtn)
        addSubview(listContainer)
        reload()
    }

    required init?(coder: NSCoder) { nil }
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }

    func reload() {
        ClipboardHistoryManager.shared.captureIfNeeded()
        listContainer.subviews.forEach { $0.removeFromSuperview() }
        rowViews.removeAll()

        let entries = Array(ClipboardHistoryManager.shared.entries.prefix(5))
        if entries.isEmpty {
            let empty = NSTextField(labelWithString: "Clipboard is empty — copy any text and it will appear here.")
            empty.alignment = .center
            empty.font = NSFont.systemFont(ofSize: 13, weight: .regular)
            empty.textColor = .secondaryLabelColor
            empty.frame = NSRect(x: 8, y: max(20, listContainer.bounds.height * 0.4), width: max(120, listContainer.bounds.width - 16), height: 24)
            empty.autoresizingMask = [.width]
            listContainer.addSubview(empty)
            layoutAll()
            return
        }

        for entry in entries {
            let singleLine = entry.text
                .replacingOccurrences(of: "\n", with: " ⏎ ")
                .trimmingCharacters(in: .whitespacesAndNewlines)
            let preview = singleLine.count > 72 ? String(singleLine.prefix(72)) + "…" : singleLine
            let chip = SuggestionChipView(frame: .zero)
            chip.title = (entry.pinned ? "📌 " : "") + preview
            chip.isPrimary = entry.pinned
            chip.onTap = { [weak self] in
                self?.onPasteText?(entry.text)
            }
            let pinBtn = ToolbarIconButton(title: entry.pinned ? "★" : "☆")
            pinBtn.isActive = entry.pinned
            pinBtn.onTap = { [weak self] in
                ClipboardHistoryManager.shared.togglePin(id: entry.id)
                self?.reload()
            }
            let delBtn = ToolbarIconButton(title: "✕")
            delBtn.onTap = { [weak self] in
                ClipboardHistoryManager.shared.remove(id: entry.id)
                self?.reload()
            }
            listContainer.addSubview(chip)
            listContainer.addSubview(pinBtn)
            listContainer.addSubview(delBtn)
            rowViews.append((chip, pinBtn, delBtn))
        }
        layoutAll()
    }

    override func layout() {
        super.layout()
        layoutAll()
    }

    private func layoutAll() {
        let topH: CGFloat = 28
        backBtn.frame = NSRect(x: 0, y: bounds.height - topH, width: 58, height: topH)
        clearBtn.frame = NSRect(x: bounds.width - 64, y: bounds.height - topH, width: 64, height: topH)
        headerLabel.frame = NSRect(x: 68, y: bounds.height - topH + 5, width: max(80, bounds.width - 140), height: 18)

        let listH = max(40, bounds.height - topH - 8)
        listContainer.frame = NSRect(x: 0, y: 0, width: bounds.width, height: listH)

        guard !rowViews.isEmpty else { return }
        let gap: CGFloat = 5
        let maxRows = CGFloat(rowViews.count)
        let rowH = min(38, max(28, (listH - gap * (maxRows - 1)) / maxRows))
        var y = listH - rowH
        for (chip, pinBtn, delBtn) in rowViews {
            let btnW: CGFloat = 34
            chip.frame = NSRect(x: 0, y: y, width: max(80, bounds.width - btnW * 2 - gap * 2), height: rowH)
            pinBtn.frame = NSRect(x: bounds.width - btnW * 2 - gap, y: y, width: btnW, height: rowH)
            delBtn.frame = NSRect(x: bounds.width - btnW, y: y, width: btnW, height: rowH)
            y -= (rowH + gap)
        }
    }
}

// MARK: - Gboard Text Editing Pad Drawer

private final class TextEditDrawerView: NSView {
    var onClose: (() -> Void)?

    private struct PadItem {
        let title: String
        let accent: Bool
        let action: () -> Void
    }

    private var gridButtons: [[ToolbarIconButton]] = []
    private let backBtn = ToolbarIconButton(title: "ABC", isAccent: true)

    override init(frame frameRect: NSRect) {
        super.init(frame: frameRect)
        backBtn.onTap = { [weak self] in self?.onClose?() }
        addSubview(backBtn)

        let rows: [[PadItem]] = [
            [
                PadItem(title: "Select All", accent: false) { KeySynthesizer.sendKeyCode(0x00, flags: [.maskCommand]) },
                PadItem(title: "Copy", accent: false) { KeySynthesizer.sendKeyCode(0x08, flags: [.maskCommand]) },
                PadItem(title: "Cut", accent: false) { KeySynthesizer.sendKeyCode(0x07, flags: [.maskCommand]) },
                PadItem(title: "Paste", accent: true) { KeySynthesizer.sendKeyCode(0x09, flags: [.maskCommand]) },
                PadItem(title: "Undo", accent: false) { KeySynthesizer.sendKeyCode(0x06, flags: [.maskCommand]) },
                PadItem(title: "Redo", accent: false) { KeySynthesizer.sendKeyCode(0x06, flags: [.maskCommand, .maskShift]) },
            ],
            [
                PadItem(title: "⇤ Line Start", accent: false) { KeySynthesizer.sendKeyCode(0x7B, flags: [.maskCommand]) },
                PadItem(title: "⌥← Word", accent: false) { KeySynthesizer.sendKeyCode(0x7B, flags: [.maskAlternate]) },
                PadItem(title: "↑", accent: false) { KeySynthesizer.sendKeyCode(0x7E) },
                PadItem(title: "Word ⌥→", accent: false) { KeySynthesizer.sendKeyCode(0x7C, flags: [.maskAlternate]) },
                PadItem(title: "Line End ⇥", accent: false) { KeySynthesizer.sendKeyCode(0x7C, flags: [.maskCommand]) },
            ],
            [
                PadItem(title: "⇧← Sel L", accent: false) { KeySynthesizer.sendKeyCode(0x7B, flags: [.maskShift]) },
                PadItem(title: "←", accent: false) { KeySynthesizer.sendKeyCode(0x7B) },
                PadItem(title: "↓", accent: false) { KeySynthesizer.sendKeyCode(0x7D) },
                PadItem(title: "→", accent: false) { KeySynthesizer.sendKeyCode(0x7C) },
                PadItem(title: "Sel R ⇧→", accent: false) { KeySynthesizer.sendKeyCode(0x7C, flags: [.maskShift]) },
            ],
            [
                PadItem(title: "⌫ Del Word", accent: false) { KeySynthesizer.sendKeyCode(0x33, flags: [.maskAlternate]) },
                PadItem(title: "⌫ Backspace", accent: false) { KeySynthesizer.sendKeyCode(0x33) },
                PadItem(title: "⌦ Fwd Del", accent: false) { KeySynthesizer.sendKeyCode(0x75) },
                PadItem(title: "Return ⏎", accent: true) { KeySynthesizer.sendKeyCode(0x24) },
            ],
        ]

        for row in rows {
            var btns: [ToolbarIconButton] = []
            for item in row {
                let b = ToolbarIconButton(title: item.title, isAccent: item.accent)
                b.onTap = item.action
                addSubview(b)
                btns.append(b)
            }
            gridButtons.append(btns)
        }
        layoutAll()
    }

    required init?(coder: NSCoder) { nil }
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }

    override func layout() {
        super.layout()
        layoutAll()
    }

    private func layoutAll() {
        let gap: CGFloat = 6
        let topH: CGFloat = 28
        backBtn.frame = NSRect(x: 0, y: bounds.height - topH, width: 64, height: topH)

        let gridH = max(60, bounds.height - topH - 8)
        let rowCount = CGFloat(gridButtons.count)
        let rowH = (gridH - gap * (rowCount - 1)) / rowCount
        var y = gridH - rowH
        for row in gridButtons {
            let count = CGFloat(row.count)
            let w = (bounds.width - gap * (count - 1)) / count
            var x: CGFloat = 0
            for b in row {
                b.frame = NSRect(x: x, y: y, width: w, height: rowH)
                x += w + gap
            }
            y -= (rowH + gap)
        }
    }
}

// MARK: - Interactive Writing Tools Drawer (Fixed Live Preview + 1-Tap Apply!)

private final class WritingToolsDrawerView: NSView {
    var onApplyText: ((String, WritingToolMode) -> Void)?
    var onCopyText: ((String) -> Void)?
    var onRequestGrab: (() -> Void)?
    var onClose: (() -> Void)?

    private var sourceText: String = ""
    private var selectedMode: WritingToolMode = .proofread
    private var previewText: String = ""

    private let backBtn = ToolbarIconButton(title: "ABC")
    private let grabBtn = ToolbarIconButton(title: "↻ Grab Text")
    private let copyBtn = ToolbarIconButton(title: "Copy")
    private let applyBtn = ToolbarIconButton(title: "✓ Apply & Replace", isAccent: true)
    private var modeButtons: [(WritingToolMode, ToolbarIconButton)] = []

    private let previewBox = NSView(frame: .zero)
    private let statusLabel = NSTextField(labelWithString: "")
    private let previewLabel = NSTextField(wrappingLabelWithString: "")

    override init(frame frameRect: NSRect) {
        super.init(frame: frameRect)
        backBtn.onTap = { [weak self] in self?.onClose?() }
        grabBtn.onTap = { [weak self] in self?.onRequestGrab?() }
        copyBtn.onTap = { [weak self] in
            guard let self = self, !self.previewText.isEmpty else { return }
            self.onCopyText?(self.previewText)
        }
        applyBtn.onTap = { [weak self] in
            guard let self = self, !self.previewText.isEmpty else { return }
            self.onApplyText?(self.previewText, self.selectedMode)
        }
        for b in [backBtn, grabBtn, copyBtn, applyBtn] { addSubview(b) }

        for mode in WritingToolMode.allCases {
            let b = ToolbarIconButton(title: mode.rawValue)
            b.onTap = { [weak self] in
                self?.selectMode(mode)
            }
            addSubview(b)
            modeButtons.append((mode, b))
        }

        previewBox.wantsLayer = true
        previewBox.layer?.cornerRadius = 10
        previewBox.layer?.borderWidth = 0.8
        addSubview(previewBox)

        statusLabel.font = NSFont.systemFont(ofSize: 11.5, weight: .semibold)
        statusLabel.textColor = .controlAccentColor
        previewBox.addSubview(statusLabel)

        previewLabel.font = NSFont.systemFont(ofSize: 13.5, weight: .regular)
        previewLabel.textColor = .labelColor
        previewLabel.maximumNumberOfLines = 4
        previewLabel.lineBreakMode = .byTruncatingTail
        previewBox.addSubview(previewLabel)

        setSourceText("")
    }

    required init?(coder: NSCoder) { nil }
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }

    func setLoading() {
        statusLabel.stringValue = "Reading text from active app…"
        previewLabel.stringValue = ""
    }

    func setSourceText(_ text: String, note: String? = nil) {
        sourceText = text.trimmingCharacters(in: .whitespacesAndNewlines)
        recompute(note: note)
    }

    private func selectMode(_ mode: WritingToolMode) {
        selectedMode = mode
        recompute(note: nil)
    }

    private func recompute(note: String?) {
        for (m, b) in modeButtons {
            b.isActive = (m == selectedMode)
        }
        if sourceText.isEmpty {
            previewText = ""
            statusLabel.stringValue = note ?? "Select text in any app (or copy text), then tap ↻ Grab Text"
            previewLabel.stringValue = "Tip: Writing Tools works offline in Safari, Notes, Messages, Mail, and Chrome with zero permissions."
        } else {
            previewText = WritingToolsEngine.transform(sourceText, mode: selectedMode)
            let changed = (previewText != sourceText)
            statusLabel.stringValue = note ?? (changed
                ? "\(selectedMode.rawValue) preview ready — tap Apply & Replace"
                : "\(selectedMode.rawValue): text already looks clean (tap another style or Apply)")
            previewLabel.stringValue = previewText
        }
        layoutAll()
    }

    override func draw(_ dirtyRect: NSRect) {
        super.draw(dirtyRect)
        let dark = effectiveAppearance.bestMatch(from: [.darkAqua, .aqua]) == .darkAqua
        previewBox.layer?.backgroundColor = (dark ? NSColor(white: 0.16, alpha: 0.90) : NSColor(white: 0.96, alpha: 0.95)).cgColor
        previewBox.layer?.borderColor = NSColor.labelColor.withAlphaComponent(dark ? 0.18 : 0.12).cgColor
    }

    override func layout() {
        super.layout()
        layoutAll()
    }

    private func layoutAll() {
        let gap: CGFloat = 6
        let modeH: CGFloat = 30
        let bottomH: CGFloat = 32

        // Top row: 7 mode tabs
        let modeW = (bounds.width - gap * CGFloat(modeButtons.count - 1)) / CGFloat(modeButtons.count)
        var mx: CGFloat = 0
        for (_, btn) in modeButtons {
            btn.frame = NSRect(x: mx, y: bounds.height - modeH, width: modeW, height: modeH)
            mx += modeW + gap
        }

        // Bottom row: ABC | Grab Text | Copy | Apply & Replace
        let backW: CGFloat = 56
        let grabW: CGFloat = 96
        let copyW: CGFloat = 66
        let applyW = max(120, bounds.width - backW - grabW - copyW - gap * 3)
        backBtn.frame = NSRect(x: 0, y: 0, width: backW, height: bottomH)
        grabBtn.frame = NSRect(x: backW + gap, y: 0, width: grabW, height: bottomH)
        copyBtn.frame = NSRect(x: backW + grabW + gap * 2, y: 0, width: copyW, height: bottomH)
        applyBtn.frame = NSRect(x: backW + grabW + copyW + gap * 3, y: 0, width: applyW, height: bottomH)

        // Middle preview box
        let boxY = bottomH + 8
        let boxH = max(56, bounds.height - modeH - bottomH - 16)
        previewBox.frame = NSRect(x: 0, y: boxY, width: bounds.width, height: boxH)
        statusLabel.frame = NSRect(x: 10, y: boxH - 22, width: max(80, bounds.width - 20), height: 16)
        previewLabel.frame = NSRect(x: 10, y: 6, width: max(80, bounds.width - 20), height: max(24, boxH - 30))
    }
}

// MARK: - Main Application Controller

final class TouchKeyboardController: NSObject, NSApplicationDelegate {
    private enum PrefKeys {
        static let autoPopup = "AutoPopupEnabled"
        static let hideWithPhysicalKeyboard = "HideWhenPhysicalKeyboardAttached"
        static let autoRotate = "AutoRotateEnabled"
        static let rotationLocked = "RotationLocked"
        static let showFloatingPill = "ShowFloatingKeyboardPill"
        static let language = "KeyboardLanguage"
        static let showNumberRow = "ShowNumberRow"
        static let doubleSpacePeriod = "DoubleSpacePeriod"
        static let oneHandedMode = "OneHandedMode"
    }

    private var statusItem: NSStatusItem!
    private var rotationStatusItem: NSStatusItem!
    private var rotationContextMenu: NSMenu!
    private var statusInfoItem: NSMenuItem!
    private var togglePanelItem: NSMenuItem!
    private var autoPopupItem: NSMenuItem!
    private var floatingPillItem: NSMenuItem!
    private var hideWithPhysicalItem: NSMenuItem!
    private var numberRowItem: NSMenuItem!
    private var doubleSpaceItem: NSMenuItem!
    private var languageItems: [KeyboardLanguage: NSMenuItem] = [:]
    private var autoRotateItem: NSMenuItem!
    private var rotationLockItem: NSMenuItem!
    private var quickRotateItem: NSMenuItem!
    private var rotationItems: [Int: NSMenuItem] = [:]
    private var rotMenuLockItem: NSMenuItem!
    private var rotMenuAutoItem: NSMenuItem!
    private var rotMenuSensorItem: NSMenuItem!
    private var rotMenuAngles: [Int: NSMenuItem] = [:]

    private var panel: TouchKeyboardPanel!
    private var edgeCapsule: KeyboardEdgeCapsulePanel!
    private var edgePillOrigin: NSPoint?
    private var glassView: NSVisualEffectView!
    private var dragBar: DragBarView!
    private var suggestionBar: GboardSuggestionStripView!
    private var rowsContainer: NSView!
    private var emojiDrawer: EmojiDrawerView!
    private var clipboardDrawer: ClipboardDrawerView!
    private var textEditDrawer: TextEditDrawerView!
    private var writingToolsDrawer: WritingToolsDrawerView!
    private var keyButtons: [KeyButtonView] = []

    private var currentPage: Int = 0
    private var drawerMode: KeyboardDrawerMode = .keys
    private var shiftMode: ShiftMode = .off
    private var lastShiftTapTime: TimeInterval = 0
    private var lastSpaceTapTime: TimeInterval = 0
    private var commandHeld: Bool = false

    // Live composing & prediction state
    private var banglaBuffer: String = ""
    private var englishWordBuffer: String = ""
    private var lastCommittedEnglishWord: String = ""
    private var statusToast: String?
    private var toastClearTimer: Timer?

    private var panelShown: Bool = false
    private var manualShowOverride: Bool = false
    private var manualDismissed: Bool = false
    private var openedByIBeam: Bool = false
    private var mouseDownWasIBeam: Bool = false
    private var customOrigin: NSPoint?
    private var nonEditableSince: TimeInterval?

    private var pollTimer: Timer?
    private var orientTimer: Timer?
    private var clipboardTimer: Timer?
    private var globalMouseMonitor: Any?
    private var globalKeyMonitor: Any?
    private var displayAsleep: Bool = false
    private var screenLocked: Bool = false
    private var savedRotationBeforeLock: Int = 0
    private var pendingAutoDeg: Int?
    private var pendingAutoSince: TimeInterval = 0
    private var lastOrientSeq: Int = -1
    private var cachedPhysAttached: Bool = false
    private var lastPhysCheckUptime: TimeInterval = -100

    private var currentLanguage: KeyboardLanguage {
        get {
            if let raw = UserDefaults.standard.string(forKey: PrefKeys.language),
               let lang = KeyboardLanguage(rawValue: raw) {
                return lang
            }
            return .english
        }
        set {
            UserDefaults.standard.set(newValue.rawValue, forKey: PrefKeys.language)
        }
    }

    private var showNumberRow: Bool {
        get {
            if UserDefaults.standard.object(forKey: PrefKeys.showNumberRow) == nil { return true }
            return UserDefaults.standard.bool(forKey: PrefKeys.showNumberRow)
        }
        set { UserDefaults.standard.set(newValue, forKey: PrefKeys.showNumberRow) }
    }

    private var doubleSpacePeriod: Bool {
        get {
            if UserDefaults.standard.object(forKey: PrefKeys.doubleSpacePeriod) == nil { return true }
            return UserDefaults.standard.bool(forKey: PrefKeys.doubleSpacePeriod)
        }
        set { UserDefaults.standard.set(newValue, forKey: PrefKeys.doubleSpacePeriod) }
    }

    private var oneHandedMode: OneHandedMode {
        get { OneHandedMode(rawValue: UserDefaults.standard.integer(forKey: PrefKeys.oneHandedMode)) ?? .full }
        set { UserDefaults.standard.set(newValue.rawValue, forKey: PrefKeys.oneHandedMode) }
    }

    private var autoPopupEnabled: Bool {
        get {
            if UserDefaults.standard.object(forKey: PrefKeys.autoPopup) == nil { return true }
            return UserDefaults.standard.bool(forKey: PrefKeys.autoPopup)
        }
        set { UserDefaults.standard.set(newValue, forKey: PrefKeys.autoPopup) }
    }

    private var showFloatingPill: Bool {
        get {
            if UserDefaults.standard.object(forKey: PrefKeys.showFloatingPill) == nil { return true }
            return UserDefaults.standard.bool(forKey: PrefKeys.showFloatingPill)
        }
        set { UserDefaults.standard.set(newValue, forKey: PrefKeys.showFloatingPill) }
    }

    private var hideWhenPhysicalKeyboardAttached: Bool {
        get {
            if UserDefaults.standard.object(forKey: PrefKeys.hideWithPhysicalKeyboard) == nil { return true }
            return UserDefaults.standard.bool(forKey: PrefKeys.hideWithPhysicalKeyboard)
        }
        set { UserDefaults.standard.set(newValue, forKey: PrefKeys.hideWithPhysicalKeyboard) }
    }

    private var autoRotateEnabled: Bool {
        get {
            if UserDefaults.standard.object(forKey: PrefKeys.autoRotate) == nil { return true }
            return UserDefaults.standard.bool(forKey: PrefKeys.autoRotate)
        }
        set { UserDefaults.standard.set(newValue, forKey: PrefKeys.autoRotate) }
    }

    private var rotationLocked: Bool {
        get {
            if UserDefaults.standard.object(forKey: PrefKeys.rotationLocked) == nil { return false }
            return UserDefaults.standard.bool(forKey: PrefKeys.rotationLocked)
        }
        set { UserDefaults.standard.set(newValue, forKey: PrefKeys.rotationLocked) }
    }

    private func isPhysicalKeyboardAttachedCached(forceRefresh: Bool = false) -> Bool {
        guard hideWhenPhysicalKeyboardAttached else { return false }
        let now = ProcessInfo.processInfo.systemUptime
        if forceRefresh || (now - lastPhysCheckUptime) >= 4.0 {
            cachedPhysAttached = SystemInspector.isPhysicalKeyboardAttached()
            lastPhysCheckUptime = now
        }
        return cachedPhysAttached
    }

    private func defaultEdgePillFrame() -> NSRect {
        let screen = NSScreen.main ?? NSScreen.screens.first
        let visible = screen?.visibleFrame ?? NSRect(x: 0, y: 0, width: 1280, height: 800)
        return NSRect(x: visible.maxX - 62, y: visible.minY + 18, width: 48, height: 36)
    }

    private func buildEdgeCapsule() {
        let frame = defaultEdgePillFrame()
        edgeCapsule = KeyboardEdgeCapsulePanel(frame: frame)
        let pill = EdgePillView(frame: NSRect(origin: .zero, size: frame.size))
        pill.autoresizingMask = [.width, .height]
        pill.onTap = { [weak self] in
            self?.togglePanelManual()
        }
        pill.onDragDelta = { [weak self] delta in
            guard let self = self else { return }
            var origin = self.edgeCapsule.frame.origin
            origin.x += delta.x
            origin.y += delta.y
            self.edgeCapsule.setFrameOrigin(origin)
            self.edgePillOrigin = origin
        }
        edgeCapsule.contentView = pill
    }

    private func updateEdgeCapsuleVisibility(physicalAttached: Bool? = nil) {
        guard edgeCapsule != nil else { return }
        let phys = physicalAttached ?? isPhysicalKeyboardAttachedCached()
        let shouldShow = showFloatingPill && !panelShown && !displayAsleep && !screenLocked && !phys
        if shouldShow {
            if !edgeCapsule.isVisible {
                if let custom = edgePillOrigin {
                    edgeCapsule.setFrameOrigin(custom)
                } else {
                    edgeCapsule.setFrame(defaultEdgePillFrame(), display: false)
                }
                edgeCapsule.orderFrontRegardless()
            }
        } else if edgeCapsule.isVisible {
            edgeCapsule.orderOut(nil)
        }
    }

    func applicationDidFinishLaunching(_ notification: Notification) {
        buildStatusMenu()
        buildRotationStatusItem()
        buildPanel()
        buildEdgeCapsule()
        installObservers()

        let trusted = SystemInspector.isAccessibilityTrusted(prompt: false)
        let physAttached = isPhysicalKeyboardAttachedCached(forceRefresh: true)
        updateStatusMenu(trusted: trusted, physicalAttached: physAttached)
        updateEdgeCapsuleVisibility(physicalAttached: physAttached)
        startPollTimer()
        syncAutoRotateState()
    }

    func applicationWillTerminate(_ notification: Notification) {
        VkbdHidClient.shared.releaseAll()
        stopOrientTimer()
        stopClipboardTimer()
        HardwareOrientationSensor.setStreamEnabled(false)
    }

    // Battery-friendly low-wakeup timers (3.0s focus poll with 1.0s tolerance; clipboard poll only when panel visible)
    private func startPollTimer() {
        guard pollTimer == nil else { return }
        let timer = Timer.scheduledTimer(withTimeInterval: 3.0, repeats: true) { [weak self] _ in
            self?.evaluateFocusState()
        }
        timer.tolerance = 1.0
        pollTimer = timer
    }

    private func stopPollTimer() {
        pollTimer?.invalidate()
        pollTimer = nil
    }

    private func startClipboardTimer() {
        guard clipboardTimer == nil else { return }
        let timer = Timer.scheduledTimer(withTimeInterval: 1.5, repeats: true) { [weak self] _ in
            guard let self = self, self.panelShown, !self.displayAsleep else { return }
            ClipboardHistoryManager.shared.captureIfNeeded()
        }
        timer.tolerance = 0.5
        clipboardTimer = timer
    }

    private func stopClipboardTimer() {
        clipboardTimer?.invalidate()
        clipboardTimer = nil
    }

    private func startOrientTimer() {
        guard orientTimer == nil else { return }
        let timer = Timer.scheduledTimer(withTimeInterval: 0.85, repeats: true) { [weak self] _ in
            self?.pollHardwareOrientation()
        }
        timer.tolerance = 0.30
        orientTimer = timer
    }

    private func stopOrientTimer() {
        orientTimer?.invalidate()
        orientTimer = nil
        pendingAutoDeg = nil
    }

    private func syncAutoRotateState() {
        let shouldRun = autoRotateEnabled && !rotationLocked && !displayAsleep && !screenLocked
        HardwareOrientationSensor.setStreamEnabled(shouldRun)
        if shouldRun {
            startOrientTimer()
        } else {
            stopOrientTimer()
        }
        updateRotationUI()
    }

    private func pollHardwareOrientation() {
        guard autoRotateEnabled, !rotationLocked, !displayAsleep, !screenLocked else { return }

        if let vkbd = HardwareOrientationSensor.readVkbdOrient() {
            if let item = rotMenuSensorItem {
                if vkbd.degrees >= 0 {
                    item.title = "Sensor Live (\(vkbd.degrees)°, \(vkbd.samples) samples)"
                } else if vkbd.stage >= 21 {
                    item.title = "Sensor Armed (\(vkbd.samples) samples)"
                } else {
                    item.title = "Sensor Initializing (st=\(vkbd.stage))"
                }
            }
            if vkbd.degrees >= 0 && vkbd.seq != lastOrientSeq {
                lastOrientSeq = vkbd.seq
                if [0, 90, 180, 270].contains(vkbd.degrees) && DisplayRotator.currentRotation() != vkbd.degrees {
                    savedRotationBeforeLock = 0
                    DisplayRotator.setRotation(vkbd.degrees)
                    DispatchQueue.main.asyncAfter(deadline: .now() + 0.2) { [weak self] in
                        self?.screenChanged()
                    }
                }
            }
            return
        }

        guard let sample = HardwareOrientationSensor.readSample() else { return }
        updateRotationSensorLabel(sample: sample)
        guard let target = HardwareOrientationSensor.targetRotation(from: sample) else {
            pendingAutoDeg = nil
            return
        }
        let current = DisplayRotator.currentRotation()
        if target == current {
            pendingAutoDeg = nil
            return
        }
        let now = ProcessInfo.processInfo.systemUptime
        if pendingAutoDeg != target {
            pendingAutoDeg = target
            pendingAutoSince = now
            return
        }
        if (now - pendingAutoSince) >= 0.45 {
            pendingAutoDeg = nil
            savedRotationBeforeLock = 0
            DisplayRotator.setRotation(target)
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.2) { [weak self] in
                self?.screenChanged()
            }
        }
    }

    private func buildRotationStatusItem() {
        rotationStatusItem = NSStatusBar.system.statusItem(withLength: NSStatusItem.squareLength)
        if let btn = rotationStatusItem.button {
            btn.target = self
            btn.action = #selector(rotationStatusButtonClicked(_:))
            btn.sendAction(on: [.leftMouseUp, .rightMouseUp])
        }

        let menu = NSMenu(title: "Display Rotation")
        rotMenuSensorItem = NSMenuItem(title: "Auto-Rotate Ready", action: nil, keyEquivalent: "")
        rotMenuSensorItem.isEnabled = false
        menu.addItem(rotMenuSensorItem)
        menu.addItem(.separator())

        rotMenuLockItem = NSMenuItem(title: "Lock Display Rotation", action: #selector(toggleRotationLock), keyEquivalent: "")
        rotMenuLockItem.target = self
        menu.addItem(rotMenuLockItem)

        rotMenuAutoItem = NSMenuItem(title: "Auto-Rotate (Hardware Sensor)", action: #selector(toggleAutoRotate), keyEquivalent: "")
        rotMenuAutoItem.target = self
        menu.addItem(rotMenuAutoItem)

        menu.addItem(.separator())
        for deg in [0, 90, 180, 270] {
            let item = NSMenuItem(title: DisplayRotator.label(for: deg), action: #selector(selectOrientation(_:)), keyEquivalent: "")
            item.target = self
            item.tag = deg
            menu.addItem(item)
            rotMenuAngles[deg] = item
        }
        rotationContextMenu = menu
        updateRotationUI()
    }

    private func updateRotationSensorLabel(sample: HardwareOrientationSensor.Sample?) {
        guard let item = rotMenuSensorItem else { return }
        if rotationLocked {
            item.title = "Rotation Locked (Sensor Off)"
        } else if !autoRotateEnabled {
            item.title = "Auto-Rotate Off (Manual)"
        } else if let s = sample {
            if s.samples > 0 {
                item.title = "Sensor Live (do=\(s.deviceOrient), \(s.samples) samples)"
            } else if s.stage >= 4 {
                item.title = "Sensor Armed (Tilt Tablet)"
            } else {
                item.title = "Sensor Initializing (st=\(s.stage))"
            }
        } else {
            item.title = "Auto-Rotate Active"
        }
    }

    private func updateRotationUI() {
        let locked = rotationLocked || !autoRotateEnabled
        dragBar?.rotationLocked = locked
        dragBar?.oneHandedMode = oneHandedMode
        dragBar?.languageTag = currentLanguage.shortCode
        if let btn = rotationStatusItem?.button {
            let symName = locked ? "lock.rotation" : "lock.rotation.open"
            let img = NSImage(systemSymbolName: symName, accessibilityDescription: locked ? "Rotation Locked" : "Auto-Rotate Unlocked")
            img?.isTemplate = true
            btn.image = img
            if img == nil { btn.title = locked ? "RL" : "AR" }
            btn.toolTip = locked
                ? "Display Rotation Locked (Click to Unlock, Right-Click for Menu)"
                : "Auto-Rotate Unlocked (Click to Lock Rotation, Right-Click for Menu)"
        }
        rotMenuLockItem?.state = rotationLocked ? .on : .off
        rotMenuAutoItem?.state = autoRotateEnabled ? .on : .off
        rotationLockItem?.state = rotationLocked ? .on : .off
        autoRotateItem?.state = autoRotateEnabled ? .on : .off
        let rot = DisplayRotator.currentRotation()
        for (deg, item) in rotMenuAngles {
            item.state = (deg == rot) ? .on : .off
        }
        updateRotationSensorLabel(sample: nil)
    }

    @objc private func rotationStatusButtonClicked(_ sender: NSStatusBarButton) {
        let isRightClick = NSApp.currentEvent?.type == .rightMouseUp
            || (NSApp.currentEvent?.modifierFlags.contains(.control) ?? false)
        if isRightClick {
            updateRotationUI()
            rotationStatusItem.menu = rotationContextMenu
            rotationStatusItem.button?.performClick(nil)
            rotationStatusItem.menu = nil
        } else {
            toggleRotationLock()
        }
    }

    private func buildStatusMenu() {
        statusItem = NSStatusBar.system.statusItem(withLength: NSStatusItem.variableLength)
        if let btn = statusItem.button {
            btn.image = NSImage(systemSymbolName: "keyboard", accessibilityDescription: "Touch Keyboard")
            if btn.image == nil { btn.title = "KB" }
            btn.toolTip = "Touch Keyboard (English & বাংলা Phonetic)"
        }

        let menu = NSMenu(title: "Touch Keyboard")
        statusInfoItem = NSMenuItem(title: "Touch Keyboard Ready", action: nil, keyEquivalent: "")
        statusInfoItem.isEnabled = false
        menu.addItem(statusInfoItem)
        menu.addItem(.separator())

        togglePanelItem = NSMenuItem(title: "Show Keyboard", action: #selector(togglePanelManual), keyEquivalent: "")
        togglePanelItem.target = self
        menu.addItem(togglePanelItem)

        let langParent = NSMenuItem(title: "Keyboard Language", action: nil, keyEquivalent: "")
        let langMenu = NSMenu(title: "Keyboard Language")
        for (idx, lang) in KeyboardLanguage.allCases.enumerated() {
            let item = NSMenuItem(title: lang.menuTitle, action: #selector(selectLanguageMenu(_:)), keyEquivalent: "")
            item.target = self
            item.tag = idx
            langMenu.addItem(item)
            languageItems[lang] = item
        }
        langParent.submenu = langMenu
        menu.addItem(langParent)

        numberRowItem = NSMenuItem(title: "Show Number & Arrow Row", action: #selector(toggleNumberRow), keyEquivalent: "")
        numberRowItem.target = self
        menu.addItem(numberRowItem)

        doubleSpaceItem = NSMenuItem(title: "Double-Space Inserts Period (. / ।)", action: #selector(toggleDoubleSpacePeriod), keyEquivalent: "")
        doubleSpaceItem.target = self
        menu.addItem(doubleSpaceItem)

        autoPopupItem = NSMenuItem(title: "Auto-Popup on Text Boxes", action: #selector(toggleAutoPopup), keyEquivalent: "")
        autoPopupItem.target = self
        menu.addItem(autoPopupItem)

        floatingPillItem = NSMenuItem(title: "Show Floating Keyboard Pill", action: #selector(toggleFloatingPill), keyEquivalent: "")
        floatingPillItem.target = self
        menu.addItem(floatingPillItem)

        hideWithPhysicalItem = NSMenuItem(title: "Hide When Physical Keyboard Attached", action: #selector(toggleHideWithPhysical), keyEquivalent: "")
        hideWithPhysicalItem.target = self
        menu.addItem(hideWithPhysicalItem)

        let resetPosItem = NSMenuItem(title: "Reset Keyboard Position", action: #selector(resetPosition), keyEquivalent: "")
        resetPosItem.target = self
        menu.addItem(resetPosItem)

        menu.addItem(.separator())

        rotationLockItem = NSMenuItem(title: "Lock Display Rotation", action: #selector(toggleRotationLock), keyEquivalent: "")
        rotationLockItem.target = self
        menu.addItem(rotationLockItem)

        autoRotateItem = NSMenuItem(title: "Auto-Rotate (Hardware Sensor)", action: #selector(toggleAutoRotate), keyEquivalent: "")
        autoRotateItem.target = self
        menu.addItem(autoRotateItem)

        quickRotateItem = NSMenuItem(title: "Rotate to Portrait (90°)", action: #selector(togglePortraitLandscape), keyEquivalent: "")
        quickRotateItem.target = self
        menu.addItem(quickRotateItem)

        let orientationParent = NSMenuItem(title: "Screen Orientation", action: nil, keyEquivalent: "")
        let orientationMenu = NSMenu(title: "Screen Orientation")
        for deg in [0, 90, 180, 270] {
            let item = NSMenuItem(title: DisplayRotator.label(for: deg), action: #selector(selectOrientation(_:)), keyEquivalent: "")
            item.target = self
            item.tag = deg
            orientationMenu.addItem(item)
            rotationItems[deg] = item
        }
        orientationParent.submenu = orientationMenu
        menu.addItem(orientationParent)

        menu.addItem(.separator())

        let lockKbItem = NSMenuItem(title: "Lock Screen Keyboard Settings…", action: #selector(openLockScreenSettings), keyEquivalent: "")
        lockKbItem.target = self
        menu.addItem(lockKbItem)

        let axItem = NSMenuItem(title: "Open Accessibility Settings…", action: #selector(openAccessibilitySettings), keyEquivalent: "")
        axItem.target = self
        menu.addItem(axItem)

        let quitItem = NSMenuItem(title: "Quit Touch Keyboard", action: #selector(quitApp), keyEquivalent: "q")
        quitItem.target = self
        menu.addItem(quitItem)

        statusItem.menu = menu
    }

    private func defaultPanelFrame() -> NSRect {
        let screen = NSScreen.main ?? NSScreen.screens.first
        let visible = screen?.visibleFrame ?? NSRect(x: 0, y: 0, width: 1280, height: 800)
        let isPortrait = visible.height > visible.width
        let maxW = max(360, visible.width - (isPortrait ? 16 : 24))

        var width: CGFloat
        let height: CGFloat
        if isPortrait {
            width = min(maxW, 920)
            height = showNumberRow ? 332 : 292
        } else {
            width = min(max(visible.width * 0.84, min(740, maxW)), min(1080, maxW))
            height = showNumberRow ? 344 : 302
        }

        let x: CGFloat
        switch oneHandedMode {
        case .full:
            x = visible.midX - width * 0.5
        case .right:
            width = min(width, max(440, min(580, maxW * 0.72)))
            x = visible.maxX - width - 12
        case .left:
            width = min(width, max(440, min(580, maxW * 0.72)))
            x = visible.minX + 12
        }
        let y = visible.minY + 12
        return NSRect(x: x, y: y, width: width, height: height)
    }

    private func buildPanel() {
        let frame = defaultPanelFrame()
        panel = TouchKeyboardPanel(frame: frame)

        glassView = NSVisualEffectView(frame: NSRect(origin: .zero, size: frame.size))
        glassView.autoresizingMask = [.width, .height]
        glassView.material = .hudWindow
        glassView.blendingMode = .behindWindow
        glassView.state = .active
        glassView.wantsLayer = true
        glassView.layer?.cornerRadius = 18
        glassView.layer?.masksToBounds = true
        glassView.layer?.borderWidth = 0.75
        glassView.layer?.borderColor = NSColor.white.withAlphaComponent(0.18).cgColor

        dragBar = DragBarView(frame: NSRect(x: 0, y: frame.height - 20, width: frame.width, height: 20))
        dragBar.autoresizingMask = [.width, .minYMargin]
        dragBar.rotationLocked = rotationLocked || !autoRotateEnabled
        dragBar.oneHandedMode = oneHandedMode
        dragBar.languageTag = currentLanguage.shortCode
        dragBar.onDragDelta = { [weak self] delta in
            guard let self = self else { return }
            var origin = self.panel.frame.origin
            origin.x += delta.x
            origin.y += delta.y
            self.panel.setFrameOrigin(origin)
            self.customOrigin = origin
        }
        dragBar.onDoubleClick = { [weak self] in self?.resetPosition() }
        dragBar.onRotateTap = { [weak self] in self?.togglePortraitLandscape() }
        dragBar.onRotationLockTap = { [weak self] in self?.toggleRotationLock() }
        dragBar.onOneHandedTap = { [weak self] in self?.cycleOneHandedMode() }
        glassView.addSubview(dragBar)

        suggestionBar = GboardSuggestionStripView(frame: NSRect(x: 10, y: frame.height - 54, width: frame.width - 20, height: 32))
        suggestionBar.autoresizingMask = [.width, .minYMargin]
        suggestionBar.onSelectSuggestion = { [weak self] word in
            self?.acceptSuggestion(word)
        }
        suggestionBar.onToolbarAction = { [weak self] action in
            self?.handleToolbarAction(action)
        }
        glassView.addSubview(suggestionBar)

        let bodyRect = NSRect(x: 10, y: 10, width: frame.width - 20, height: frame.height - 68)
        rowsContainer = NSView(frame: bodyRect)
        rowsContainer.autoresizingMask = [.width, .height]
        glassView.addSubview(rowsContainer)

        emojiDrawer = EmojiDrawerView(frame: bodyRect)
        emojiDrawer.autoresizingMask = [.width, .height]
        emojiDrawer.isHidden = true
        emojiDrawer.onSelectEmoji = { [weak self] emoji in
            self?.commitBanglaIfNeeded(appendSuffix: nil)
            KeySynthesizer.pasteUnicode(emoji, restoreClipboard: true)
            self?.englishWordBuffer = ""
            self?.refreshSuggestionStrip()
        }
        emojiDrawer.onClose = { [weak self] in self?.setDrawer(.keys) }
        glassView.addSubview(emojiDrawer)

        clipboardDrawer = ClipboardDrawerView(frame: bodyRect)
        clipboardDrawer.autoresizingMask = [.width, .height]
        clipboardDrawer.isHidden = true
        clipboardDrawer.onPasteText = { [weak self] text in
            self?.commitBanglaIfNeeded(appendSuffix: nil)
            KeySynthesizer.pasteUnicode(text, restoreClipboard: true)
            self?.showToast("✓ Pasted from Clipboard")
            self?.setDrawer(.keys)
        }
        clipboardDrawer.onClose = { [weak self] in self?.setDrawer(.keys) }
        glassView.addSubview(clipboardDrawer)

        textEditDrawer = TextEditDrawerView(frame: bodyRect)
        textEditDrawer.autoresizingMask = [.width, .height]
        textEditDrawer.isHidden = true
        textEditDrawer.onClose = { [weak self] in self?.setDrawer(.keys) }
        glassView.addSubview(textEditDrawer)

        writingToolsDrawer = WritingToolsDrawerView(frame: bodyRect)
        writingToolsDrawer.autoresizingMask = [.width, .height]
        writingToolsDrawer.isHidden = true
        writingToolsDrawer.onClose = { [weak self] in self?.setDrawer(.keys) }
        writingToolsDrawer.onRequestGrab = { [weak self] in self?.grabTextForWritingTools() }
        writingToolsDrawer.onCopyText = { [weak self] text in
            let pb = NSPasteboard.general
            pb.clearContents()
            pb.setString(text, forType: .string)
            ClipboardHistoryManager.shared.record(text)
            self?.showToast("✓ Copied rewritten text")
        }
        writingToolsDrawer.onApplyText = { [weak self] text, mode in
            KeySynthesizer.pasteUnicode(text, restoreClipboard: true)
            self?.showToast("✓ Applied \(mode.rawValue)")
            self?.setDrawer(.keys)
        }
        glassView.addSubview(writingToolsDrawer)

        panel.contentView = glassView
        rebuildKeys()
        refreshSuggestionStrip()
    }

    private func showToast(_ message: String, duration: TimeInterval = 2.0) {
        statusToast = message
        toastClearTimer?.invalidate()
        refreshSuggestionStrip()
        toastClearTimer = Timer.scheduledTimer(withTimeInterval: duration, repeats: false) { [weak self] _ in
            self?.statusToast = nil
            self?.refreshSuggestionStrip()
        }
    }

    private func setDrawer(_ mode: KeyboardDrawerMode) {
        drawerMode = mode
        rowsContainer.isHidden = (mode != .keys)
        emojiDrawer.isHidden = (mode != .emoji)
        clipboardDrawer.isHidden = (mode != .clipboard)
        textEditDrawer.isHidden = (mode != .textEdit)
        writingToolsDrawer.isHidden = (mode != .writingTools)

        if mode == .clipboard {
            clipboardDrawer.reload()
        } else if mode == .writingTools {
            grabTextForWritingTools()
        }
        refreshSuggestionStrip()
    }

    private func grabTextForWritingTools() {
        commitBanglaIfNeeded(appendSuffix: nil)
        writingToolsDrawer.setLoading()
        WritingToolsEngine.captureFocusedText { [weak self] grabbed, selectedAll in
            guard let self = self else { return }
            if let text = grabbed, !text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
                let note = selectedAll ? "Captured field text — pick a style and tap Apply & Replace" : nil
                self.writingToolsDrawer.setSourceText(text, note: note)
            } else {
                self.writingToolsDrawer.setSourceText("", note: "No text found — click inside a text box or copy text, then tap ↻ Grab Text")
            }
        }
    }

    private func handleToolbarAction(_ action: GboardToolbarAction) {
        switch action {
        case .writingTools:
            setDrawer(drawerMode == .writingTools ? .keys : .writingTools)
        case .emoji:
            setDrawer(drawerMode == .emoji ? .keys : .emoji)
        case .clipboard:
            setDrawer(drawerMode == .clipboard ? .keys : .clipboard)
        case .textEdit:
            setDrawer(drawerMode == .textEdit ? .keys : .textEdit)
        case .languageQuick:
            switchLanguage(to: currentLanguage.quickToggleNext)
        }
    }

    private func switchLanguage(to next: KeyboardLanguage) {
        commitBanglaIfNeeded(appendSuffix: nil)
        englishWordBuffer = ""
        currentLanguage = next
        currentPage = 0
        shiftMode = .off
        if drawerMode != .keys { setDrawer(.keys) }
        rebuildKeys()
        updateRotationUI()
        showToast("🌐 \(next.menuTitle)", duration: 1.4)
        let trusted = SystemInspector.isAccessibilityTrusted(prompt: false)
        updateStatusMenu(trusted: trusted, physicalAttached: isPhysicalKeyboardAttachedCached())
    }

    private func cycleOneHandedMode() {
        oneHandedMode = oneHandedMode.next
        customOrigin = nil
        let target = defaultPanelFrame()
        panel.setFrame(target, display: true)
        rebuildKeys()
        updateRotationUI()
        showToast("◧ \(oneHandedMode.label)", duration: 1.3)
    }

    private func refreshSuggestionStrip() {
        let composing: String
        let suggestions: [String]
        if currentLanguage == .banglaPhonetic {
            if banglaBuffer.isEmpty {
                composing = ""
                suggestions = BanglaPhoneticEngine.defaultSuggestions()
            } else {
                let cands = BanglaPhoneticEngine.candidates(for: banglaBuffer)
                let top = cands.first ?? banglaBuffer
                composing = "\(banglaBuffer) → \(top)"
                suggestions = cands
            }
        } else if currentLanguage == .banglaDirect {
            composing = ""
            suggestions = BanglaPhoneticEngine.defaultSuggestions()
        } else {
            composing = ""
            suggestions = EnglishSuggestionEngine.shared.suggestions(
                for: englishWordBuffer,
                previousWord: lastCommittedEnglishWord
            )
        }
        suggestionBar?.update(
            composing: composing,
            suggestions: suggestions,
            language: currentLanguage,
            drawer: drawerMode,
            status: statusToast
        )
    }

    private func commitBanglaIfNeeded(appendSuffix: String?) {
        guard currentLanguage == .banglaPhonetic, !banglaBuffer.isEmpty else {
            if let suffix = appendSuffix {
                KeySynthesizer.sendText(suffix, keyCode: nil, commandHeld: false)
            }
            return
        }
        let chosen = BanglaPhoneticEngine.candidates(for: banglaBuffer).first ?? banglaBuffer
        banglaBuffer = ""
        let payload = chosen + (appendSuffix ?? "")
        KeySynthesizer.pasteUnicode(payload, restoreClipboard: true)
        refreshSuggestionStrip()
    }

    private func acceptSuggestion(_ word: String) {
        if currentLanguage == .banglaPhonetic {
            banglaBuffer = ""
            KeySynthesizer.pasteUnicode(word + " ", restoreClipboard: true)
            refreshSuggestionStrip()
            return
        }
        if currentLanguage == .banglaDirect {
            KeySynthesizer.pasteUnicode(word + " ", restoreClipboard: true)
            refreshSuggestionStrip()
            return
        }

        // English suggestion / autocorrect replacement
        if !englishWordBuffer.isEmpty {
            KeySynthesizer.sendBackspaces(englishWordBuffer.count)
        }
        KeySynthesizer.sendText(word + " ", keyCode: nil, commandHeld: false)
        lastCommittedEnglishWord = word
        englishWordBuffer = ""
        if shiftMode == .once { shiftMode = .off }
        refreshKeyLabels()
        refreshSuggestionStrip()
    }

    private func rebuildKeys() {
        rowsContainer.subviews.forEach { $0.removeFromSuperview() }
        keyButtons.removeAll()

        let rows = KeyboardLayouts.rows(for: currentLanguage, page: currentPage, showNumberRow: showNumberRow)
        let totalW = rowsContainer.bounds.width
        let totalH = rowsContainer.bounds.height
        let rowGap: CGFloat = 6
        let keyGap: CGFloat = 5.5

        let rowWeights: [CGFloat] = rows.count == 5 ? [0.76, 1.0, 1.0, 1.0, 1.0] : [1.0, 1.0, 1.0, 1.0]
        let sumRowWeights = rowWeights.reduce(0, +)
        let usableH = totalH - rowGap * CGFloat(rows.count - 1)

        var yCursor = totalH
        for (rowIdx, row) in rows.enumerated() {
            let rh = usableH * (rowWeights[rowIdx] / sumRowWeights)
            yCursor -= rh
            let totalKeyWeight = row.reduce(CGFloat(0)) { $0 + $1.weight }
            let usableW = totalW - keyGap * CGFloat(row.count - 1)
            var xCursor: CGFloat = 0

            for spec in row {
                let kw = usableW * (spec.weight / totalKeyWeight)
                let btn = KeyButtonView(spec: spec)
                btn.frame = NSRect(x: xCursor, y: yCursor, width: kw, height: rh)
                btn.onPress = { [weak self] pressedSpec in
                    self?.handleKeyPress(pressedSpec)
                }
                btn.onAlternatePress = { [weak self] altSpec in
                    self?.handleAlternateKeyPress(altSpec)
                }
                btn.onSpaceGlideStep = { [weak self] steps in
                    self?.handleSpaceGlide(steps)
                }
                btn.onBackspaceWordDelete = { [weak self] in
                    self?.handleBackspaceWordDelete()
                }
                rowsContainer.addSubview(btn)
                keyButtons.append(btn)
                xCursor += kw + keyGap
            }
            yCursor -= rowGap
        }
        refreshKeyLabels()
    }

    private func refreshKeyLabels() {
        let shifted = (shiftMode != .off)
        for btn in keyButtons {
            btn.subLabel = ""
            switch btn.spec.action {
            case .char(let lower, let upper, _, let alt):
                btn.displayTitle = shifted ? upper : lower
                btn.subLabel = alt ?? ""
                btn.isActiveHighlight = false
                btn.isAccent = false
            case .special(let title, _, _, let accent):
                btn.displayTitle = title
                btn.isActiveHighlight = false
                btn.isAccent = accent
            case .space:
                btn.displayTitle = currentLanguage.spacebarLabel
                btn.isActiveHighlight = false
                btn.isAccent = false
            case .backspace:
                btn.displayTitle = "⌫"
                btn.isActiveHighlight = false
                btn.isAccent = false
            case .shift:
                btn.displayTitle = (shiftMode == .capsLock) ? "⇪" : "⇧"
                btn.isActiveHighlight = shifted
                btn.isAccent = false
            case .switchPage(let target):
                btn.displayTitle = target == 0 ? (currentLanguage == .banglaDirect ? "কখ" : "ABC") : (target == 1 ? "123" : "#+=")
                btn.isActiveHighlight = false
                btn.isAccent = false
            case .languageSwitch:
                btn.displayTitle = "🌐 \(currentLanguage.shortCode)"
                btn.isActiveHighlight = (currentLanguage != .english)
                btn.isAccent = false
            case .commandToggle:
                btn.displayTitle = "⌘"
                btn.isActiveHighlight = commandHeld
                btn.isAccent = false
            case .dismiss:
                btn.displayTitle = "⌨︎▾"
                btn.isActiveHighlight = false
                btn.isAccent = false
            }
        }
    }

    private func handleSpaceGlide(_ steps: Int) {
        commitBanglaIfNeeded(appendSuffix: nil)
        englishWordBuffer = ""
        let code: CGKeyCode = steps > 0 ? 0x7C : 0x7B // Right / Left Arrow
        for _ in 0..<min(abs(steps), 6) {
            KeySynthesizer.sendKeyCode(code)
        }
        refreshSuggestionStrip()
    }

    private func handleBackspaceWordDelete() {
        if !banglaBuffer.isEmpty {
            banglaBuffer = ""
            refreshSuggestionStrip()
            return
        }
        englishWordBuffer = ""
        KeySynthesizer.sendKeyCode(0x33, flags: [.maskAlternate]) // Option+Backspace
        refreshSuggestionStrip()
    }

    private func handleAlternateKeyPress(_ spec: KeySpec) {
        switch spec.action {
        case .languageSwitch:
            switchLanguage(to: currentLanguage.cycleAllNext)
        case .char(_, _, _, let alt):
            guard let altText = alt, !altText.isEmpty else { return }
            commitBanglaIfNeeded(appendSuffix: nil)
            englishWordBuffer = ""
            KeySynthesizer.sendText(altText, keyCode: nil, commandHeld: false)
            refreshSuggestionStrip()
        default:
            break
        }
    }

    private func handleKeyPress(_ spec: KeySpec) {
        switch spec.action {
        case .char(let lower, let upper, let keyCode, _):
            let text = (shiftMode != .off) ? upper : lower

            // Bangla Phonetic composing path (only for page 0 ASCII letters without Cmd)
            if currentLanguage == .banglaPhonetic && currentPage == 0 && !commandHeld,
               let first = text.first, text.count == 1,
               (first.isASCII && (first.isLetter || first == "^" || first == "`")) {
                banglaBuffer.append(first)
                if shiftMode == .once { shiftMode = .off }
                refreshKeyLabels()
                refreshSuggestionStrip()
                return
            }

            if currentLanguage == .banglaPhonetic && !banglaBuffer.isEmpty {
                commitBanglaIfNeeded(appendSuffix: text)
                if shiftMode == .once { shiftMode = .off }
                if commandHeld { commandHeld = false }
                refreshKeyLabels()
                return
            }

            KeySynthesizer.sendText(text, keyCode: keyCode, commandHeld: commandHeld)

            if currentLanguage == .english && !commandHeld && currentPage == 0 {
                if let ch = text.first, text.count == 1, (ch.isLetter || ch == "'") {
                    englishWordBuffer.append(ch)
                } else {
                    if !englishWordBuffer.isEmpty { lastCommittedEnglishWord = englishWordBuffer }
                    englishWordBuffer = ""
                }
            } else {
                englishWordBuffer = ""
            }

            if shiftMode == .once { shiftMode = .off }
            if commandHeld { commandHeld = false }
            refreshKeyLabels()
            refreshSuggestionStrip()

        case .space:
            let now = ProcessInfo.processInfo.systemUptime
            if currentLanguage == .banglaPhonetic && !banglaBuffer.isEmpty {
                commitBanglaIfNeeded(appendSuffix: " ")
                lastSpaceTapTime = now
                if shiftMode == .once { shiftMode = .off }
                refreshKeyLabels()
                return
            }
            if doubleSpacePeriod && !commandHeld && (now - lastSpaceTapTime) < 0.36 && englishWordBuffer.isEmpty && !lastCommittedEnglishWord.isEmpty {
                // Replace trailing space with ". " or "। "
                let punct = (currentLanguage == .english) ? ". " : "। "
                KeySynthesizer.sendKeyCode(0x33)
                usleep(8_000)
                KeySynthesizer.sendText(punct, keyCode: nil, commandHeld: false)
                lastSpaceTapTime = 0
                lastCommittedEnglishWord = ""
                return
            }
            lastSpaceTapTime = now
            if !englishWordBuffer.isEmpty {
                lastCommittedEnglishWord = englishWordBuffer
                englishWordBuffer = ""
            }
            var flags: CGEventFlags = []
            if commandHeld { flags.insert(.maskCommand) }
            KeySynthesizer.sendKeyCode(0x31, flags: flags)
            if shiftMode == .once { shiftMode = .off }
            if commandHeld { commandHeld = false }
            refreshKeyLabels()
            refreshSuggestionStrip()

        case .backspace:
            if currentLanguage == .banglaPhonetic && !banglaBuffer.isEmpty {
                banglaBuffer.removeLast()
                refreshSuggestionStrip()
                return
            }
            if !englishWordBuffer.isEmpty {
                englishWordBuffer.removeLast()
            }
            var flags: CGEventFlags = []
            if commandHeld { flags.insert(.maskCommand) }
            KeySynthesizer.sendKeyCode(0x33, flags: flags)
            if commandHeld { commandHeld = false }
            refreshKeyLabels()
            refreshSuggestionStrip()

        case .special(_, let code, _, _):
            if code == 0x24 && currentLanguage == .banglaPhonetic && !banglaBuffer.isEmpty {
                commitBanglaIfNeeded(appendSuffix: nil)
                usleep(20_000)
            } else if currentLanguage == .banglaPhonetic && !banglaBuffer.isEmpty {
                commitBanglaIfNeeded(appendSuffix: nil)
            }
            englishWordBuffer = ""
            var flags: CGEventFlags = []
            if commandHeld { flags.insert(.maskCommand) }
            if shiftMode != .off { flags.insert(.maskShift) }
            KeySynthesizer.sendKeyCode(code, flags: flags)
            if shiftMode == .once { shiftMode = .off }
            if commandHeld { commandHeld = false }
            refreshKeyLabels()
            refreshSuggestionStrip()

        case .shift:
            let now = ProcessInfo.processInfo.systemUptime
            if shiftMode == .off {
                shiftMode = .once
            } else if shiftMode == .once && (now - lastShiftTapTime) < 0.45 {
                shiftMode = .capsLock
            } else {
                shiftMode = .off
            }
            lastShiftTapTime = now
            refreshKeyLabels()

        case .switchPage(let target):
            commitBanglaIfNeeded(appendSuffix: nil)
            currentPage = max(0, min(2, target))
            if currentPage != 0 && shiftMode == .once { shiftMode = .off }
            rebuildKeys()

        case .languageSwitch:
            if shiftMode != .off {
                switchLanguage(to: currentLanguage.cycleAllNext)
            } else {
                switchLanguage(to: currentLanguage.quickToggleNext)
            }

        case .commandToggle:
            commandHeld.toggle()
            refreshKeyLabels()

        case .dismiss:
            commitBanglaIfNeeded(appendSuffix: nil)
            manualShowOverride = false
            manualDismissed = true
            hidePanel()
        }
    }

    private func installObservers() {
        let wsCenter = NSWorkspace.shared.notificationCenter
        wsCenter.addObserver(self, selector: #selector(appChanged), name: NSWorkspace.didActivateApplicationNotification, object: nil)
        wsCenter.addObserver(self, selector: #selector(handleDisplaySleep), name: NSWorkspace.screensDidSleepNotification, object: nil)
        wsCenter.addObserver(self, selector: #selector(handleDisplaySleep), name: NSWorkspace.willSleepNotification, object: nil)
        wsCenter.addObserver(self, selector: #selector(handleDisplayWake), name: NSWorkspace.screensDidWakeNotification, object: nil)
        wsCenter.addObserver(self, selector: #selector(handleDisplayWake), name: NSWorkspace.didWakeNotification, object: nil)
        NotificationCenter.default.addObserver(self, selector: #selector(screenChanged), name: NSApplication.didChangeScreenParametersNotification, object: nil)

        let distCenter = DistributedNotificationCenter.default()
        distCenter.addObserver(self, selector: #selector(handleScreenLocked), name: NSNotification.Name("com.apple.screenIsLocked"), object: nil)
        distCenter.addObserver(self, selector: #selector(handleScreenUnlocked), name: NSNotification.Name("com.apple.screenIsUnlocked"), object: nil)

        globalMouseMonitor = NSEvent.addGlobalMonitorForEvents(matching: [.leftMouseDown, .leftMouseUp]) { [weak self] event in
            guard let self = self, !self.displayAsleep, !self.screenLocked else { return }
            let loc = NSEvent.mouseLocation
            if self.panelShown && self.panel.frame.contains(loc) { return }
            if self.edgeCapsule != nil && self.edgeCapsule.isVisible && self.edgeCapsule.frame.contains(loc) { return }

            if event.type == .leftMouseDown {
                self.mouseDownWasIBeam = SystemInspector.isIBeamCursorActive()
                return
            }

            let downIBeam = self.mouseDownWasIBeam
            self.mouseDownWasIBeam = false
            self.englishWordBuffer = ""
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.06) { [weak self] in
                guard let self = self, !self.displayAsleep, !self.screenLocked else { return }
                let physAttached = self.isPhysicalKeyboardAttachedCached(forceRefresh: true)
                let trusted = SystemInspector.isAccessibilityTrusted(prompt: false)
                let iBeamNow = downIBeam || SystemInspector.isIBeamCursorActive()
                let axEditable = trusted ? SystemInspector.isEditableTextFocused() : false
                let hitText = iBeamNow || axEditable

                if self.autoPopupEnabled && !physAttached && hitText {
                    self.manualDismissed = false
                    self.openedByIBeam = iBeamNow && !axEditable
                    if !self.panelShown {
                        self.showPanel()
                    }
                } else if !trusted && self.openedByIBeam && !self.manualShowOverride && self.panelShown && !hitText {
                    self.openedByIBeam = false
                    self.hidePanel()
                }
                self.evaluateFocusState()
            }
        }

        globalKeyMonitor = NSEvent.addGlobalMonitorForEvents(matching: [.keyDown]) { [weak self] event in
            guard let self = self, !self.displayAsleep else { return }
            let tag = event.cgEvent?.getIntegerValueField(.eventSourceUserData) ?? 0
            if tag == KeySynthesizer.syntheticMagic { return }
            if (ProcessInfo.processInfo.systemUptime - KeySynthesizer.lastInjectedUptime) < 0.45 { return }
            if self.hideWhenPhysicalKeyboardAttached {
                self.manualShowOverride = false
                self.openedByIBeam = false
                self.manualDismissed = true
                if self.panelShown { self.hidePanel() }
            }
        }
    }

    @objc private func handleScreenLocked() {
        screenLocked = true
        stopPollTimer()
        stopClipboardTimer()
        syncAutoRotateState()
        if panelShown { hidePanel() }
        updateEdgeCapsuleVisibility()
    }

    @objc private func handleScreenUnlocked() {
        screenLocked = false
        savedRotationBeforeLock = 0
        if !displayAsleep { startPollTimer() }
        syncAutoRotateState()
        updateEdgeCapsuleVisibility()
        evaluateFocusState()
    }

    @objc private func handleDisplaySleep() {
        displayAsleep = true
        stopPollTimer()
        stopClipboardTimer()
        syncAutoRotateState()
        if panelShown { hidePanel() }
        updateEdgeCapsuleVisibility()
    }

    @objc private func handleDisplayWake() {
        displayAsleep = false
        startPollTimer()
        syncAutoRotateState()
        let phys = isPhysicalKeyboardAttachedCached(forceRefresh: true)
        updateEdgeCapsuleVisibility(physicalAttached: phys)
        evaluateFocusState()
    }

    @objc private func appChanged() {
        guard !displayAsleep else { return }
        manualDismissed = false
        banglaBuffer = ""
        englishWordBuffer = ""
        refreshSuggestionStrip()
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.08) { [weak self] in
            self?.evaluateFocusState()
        }
    }

    @objc private func screenChanged() {
        customOrigin = nil
        edgePillOrigin = nil
        let target = defaultPanelFrame()
        panel.setFrame(target, display: true)
        rebuildKeys()
        if edgeCapsule != nil {
            edgeCapsule.setFrame(defaultEdgePillFrame(), display: true)
        }
        let trusted = SystemInspector.isAccessibilityTrusted(prompt: false)
        let physAttached = isPhysicalKeyboardAttachedCached(forceRefresh: true)
        updateStatusMenu(trusted: trusted, physicalAttached: physAttached)
        updateEdgeCapsuleVisibility(physicalAttached: physAttached)
    }

    private func evaluateFocusState() {
        guard !displayAsleep, !screenLocked else { return }
        let trusted = SystemInspector.isAccessibilityTrusted(prompt: false)
        let physAttached = isPhysicalKeyboardAttachedCached()
        updateStatusMenu(trusted: trusted, physicalAttached: physAttached)
        updateEdgeCapsuleVisibility(physicalAttached: physAttached)

        if hideWhenPhysicalKeyboardAttached && physAttached {
            openedByIBeam = false
            if panelShown { hidePanel() }
            return
        }

        if manualShowOverride {
            if !panelShown { showPanel() }
            return
        }

        guard autoPopupEnabled else {
            if panelShown { hidePanel() }
            return
        }

        if !trusted { return }

        let editable = SystemInspector.isEditableTextFocused()
        if editable {
            nonEditableSince = nil
            if !manualDismissed && !panelShown {
                showPanel()
            }
        } else if !openedByIBeam {
            manualDismissed = false
            let now = ProcessInfo.processInfo.systemUptime
            if nonEditableSince == nil {
                nonEditableSince = now
            } else if panelShown && (now - (nonEditableSince ?? now)) >= 0.25 {
                hidePanel()
            }
        }
    }

    private func showPanel() {
        var target = defaultPanelFrame()
        if let custom = customOrigin {
            target.origin = custom
        }
        let start = NSRect(x: target.origin.x, y: target.origin.y - 26, width: target.width, height: target.height)
        panel.alphaValue = 0
        panel.setFrame(start, display: false)
        panel.orderFrontRegardless()
        panelShown = true
        togglePanelItem.title = "Hide Keyboard"
        ClipboardHistoryManager.shared.captureIfNeeded()
        startClipboardTimer()
        refreshSuggestionStrip()
        updateEdgeCapsuleVisibility()

        NSAnimationContext.runAnimationGroup { ctx in
            ctx.duration = 0.16
            ctx.timingFunction = CAMediaTimingFunction(name: .easeOut)
            panel.animator().setFrame(target, display: true)
            panel.animator().alphaValue = 1
        }
    }

    private func hidePanel() {
        guard panelShown else { return }
        panelShown = false
        openedByIBeam = false
        stopClipboardTimer()
        if drawerMode != .keys { setDrawer(.keys) }
        togglePanelItem.title = "Show Keyboard"
        let current = panel.frame
        let end = NSRect(x: current.origin.x, y: current.origin.y - 22, width: current.width, height: current.height)

        NSAnimationContext.runAnimationGroup({ ctx in
            ctx.duration = 0.13
            ctx.timingFunction = CAMediaTimingFunction(name: .easeIn)
            panel.animator().setFrame(end, display: true)
            panel.animator().alphaValue = 0
        }, completionHandler: { [weak self] in
            DispatchQueue.main.async {
                guard let self = self, !self.panelShown else { return }
                self.panel.orderOut(nil)
                self.updateEdgeCapsuleVisibility()
            }
        })
    }

    private func updateStatusMenu(trusted: Bool, physicalAttached: Bool = false) {
        autoPopupItem.state = autoPopupEnabled ? .on : .off
        floatingPillItem?.state = showFloatingPill ? .on : .off
        hideWithPhysicalItem.state = hideWhenPhysicalKeyboardAttached ? .on : .off
        numberRowItem?.state = showNumberRow ? .on : .off
        doubleSpaceItem?.state = doubleSpacePeriod ? .on : .off
        for (lang, item) in languageItems {
            item.state = (lang == currentLanguage) ? .on : .off
        }
        updateRotationUI()

        let rot = DisplayRotator.currentRotation()
        for (deg, item) in rotationItems {
            item.state = (deg == rot) ? .on : .off
        }
        quickRotateItem.title = (rot == 90 || rot == 270)
            ? "Rotate to Landscape (0°)"
            : "Rotate to Portrait (90°)"

        let rotShort = (rot == 90 || rot == 270) ? "Portrait \(rot)°" : "Landscape \(rot)°"
        let lockTag = (rotationLocked || !autoRotateEnabled) ? "Locked" : "Auto"
        let langTag = currentLanguage.shortCode
        if !autoPopupEnabled {
            statusInfoItem.title = "Auto-Popup Off · \(langTag) · \(rotShort) (\(lockTag))"
        } else if hideWhenPhysicalKeyboardAttached && physicalAttached {
            statusInfoItem.title = "Paused (Physical KB) · \(langTag) · \(rotShort)"
        } else {
            statusInfoItem.title = "Gboard Ready · \(langTag) · \(rotShort) (\(lockTag))"
        }
    }

    @objc private func togglePanelManual() {
        if panelShown {
            manualShowOverride = false
            openedByIBeam = false
            manualDismissed = true
            hidePanel()
        } else {
            manualShowOverride = true
            openedByIBeam = false
            manualDismissed = false
            showPanel()
        }
    }

    @objc private func selectLanguageMenu(_ sender: NSMenuItem) {
        let all = KeyboardLanguage.allCases
        guard sender.tag >= 0 && sender.tag < all.count else { return }
        switchLanguage(to: all[sender.tag])
    }

    @objc private func toggleNumberRow() {
        showNumberRow.toggle()
        customOrigin = nil
        panel.setFrame(defaultPanelFrame(), display: true)
        rebuildKeys()
        updateStatusMenu(trusted: SystemInspector.isAccessibilityTrusted(prompt: false), physicalAttached: isPhysicalKeyboardAttachedCached())
    }

    @objc private func toggleDoubleSpacePeriod() {
        doubleSpacePeriod.toggle()
        updateStatusMenu(trusted: SystemInspector.isAccessibilityTrusted(prompt: false), physicalAttached: isPhysicalKeyboardAttachedCached())
    }

    @objc private func toggleAutoPopup() {
        autoPopupEnabled.toggle()
        manualShowOverride = false
        openedByIBeam = false
        manualDismissed = false
        evaluateFocusState()
    }

    @objc private func toggleFloatingPill() {
        showFloatingPill.toggle()
        updateEdgeCapsuleVisibility()
        evaluateFocusState()
    }

    @objc private func toggleHideWithPhysical() {
        hideWhenPhysicalKeyboardAttached.toggle()
        _ = isPhysicalKeyboardAttachedCached(forceRefresh: true)
        evaluateFocusState()
    }

    @objc private func toggleRotationLock() {
        rotationLocked.toggle()
        if !rotationLocked && !autoRotateEnabled {
            autoRotateEnabled = true
        }
        syncAutoRotateState()
        evaluateFocusState()
    }

    @objc private func toggleAutoRotate() {
        autoRotateEnabled.toggle()
        if autoRotateEnabled {
            rotationLocked = false
        }
        syncAutoRotateState()
        evaluateFocusState()
    }

    @objc private func togglePortraitLandscape() {
        let cur = DisplayRotator.currentRotation()
        let next = (cur == 90 || cur == 270) ? 0 : 90
        savedRotationBeforeLock = 0
        rotationLocked = true
        syncAutoRotateState()
        DisplayRotator.setRotation(next)
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.2) { [weak self] in
            self?.screenChanged()
        }
    }

    @objc private func selectOrientation(_ sender: NSMenuItem) {
        savedRotationBeforeLock = 0
        rotationLocked = true
        syncAutoRotateState()
        DisplayRotator.setRotation(sender.tag)
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.2) { [weak self] in
            self?.screenChanged()
        }
    }

    @objc private func resetPosition() {
        customOrigin = nil
        oneHandedMode = .full
        let target = defaultPanelFrame()
        panel.setFrame(target, display: true)
        rebuildKeys()
        updateRotationUI()
    }

    @objc private func openLockScreenSettings() {
        if let url = URL(string: "x-apple.systempreferences:com.apple.Lock-Screen-Settings.extension") {
            NSWorkspace.shared.open(url)
        }
    }

    @objc private func openAccessibilitySettings() {
        if let url = URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility") {
            NSWorkspace.shared.open(url)
        }
    }

    @objc private func quitApp() {
        NSApplication.shared.terminate(nil)
    }
}

// MARK: - Entry Point

MainActor.assumeIsolated {
    let app = NSApplication.shared
    let controller = TouchKeyboardController()
    app.delegate = controller
    _ = app.setActivationPolicy(.accessory)
    withExtendedLifetime(controller) {
        app.run()
    }
}
