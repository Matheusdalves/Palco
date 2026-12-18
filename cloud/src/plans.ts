// Planos do Palco, aprovados pelo Matheus em 16/12/2026.
// Cobrado agora: "preço de fundador" (lançamento); quem assina mantém enquanto continuar assinando.
// full*: preço cheio, mostrado riscado na página e usado depois que houver comunidade e conteúdo.
// Preços em centavos de real.
export interface Plan {
  id: string;
  name: string;
  pro: boolean;            // libera o Palco Pro no computador
  songs: number;           // músicas na nuvem (o próprio cliente envia)
  devices: number;         // aparelhos incluídos (computador, celular ou tablet)
  monthlyCents: number;    // fundador
  yearlyCents: number;     // fundador
  fullMonthlyCents: number;
  fullYearlyCents: number;
}

export const PLANS: Plan[] = [
  { id: "pro", name: "Palco Pro", pro: true, songs: 0, devices: 3, monthlyCents: 1990, yearlyCents: 14700, fullMonthlyCents: 2700, fullYearlyCents: 19700 },
  { id: "nuvem20", name: "Nuvem 20 músicas", pro: false, songs: 20, devices: 3, monthlyCents: 990, yearlyCents: 8900, fullMonthlyCents: 1490, fullYearlyCents: 12900 },
  { id: "nuvem50", name: "Nuvem 50 músicas", pro: false, songs: 50, devices: 3, monthlyCents: 1490, yearlyCents: 11900, fullMonthlyCents: 2490, fullYearlyCents: 19900 },
  { id: "nuvem100", name: "Nuvem 100 músicas", pro: false, songs: 100, devices: 3, monthlyCents: 2490, yearlyCents: 19900, fullMonthlyCents: 3990, fullYearlyCents: 32900 },
  // Pro + nuvem (desconto na nuvem)
  { id: "pro_nuvem20", name: "Pro + Nuvem 20", pro: true, songs: 20, devices: 3, monthlyCents: 2490, yearlyCents: 17900, fullMonthlyCents: 3790, fullYearlyCents: 27900 },
  { id: "pro_nuvem50", name: "Pro + Nuvem 50", pro: true, songs: 50, devices: 3, monthlyCents: 2990, yearlyCents: 21900, fullMonthlyCents: 4490, fullYearlyCents: 32900 },
  { id: "pro_nuvem100", name: "Pro + Nuvem 100", pro: true, songs: 100, devices: 3, monthlyCents: 3790, yearlyCents: 28900, fullMonthlyCents: 5490, fullYearlyCents: 41900 },
];

export const EXTRA_DEVICE = { monthlyCents: 490, yearlyCents: 4900 };
// Pedido do Matheus (16/12/2026): todo plano inclui 3 aparelhos; acima disso, aparelho extra pago.
export const INCLUDED_DEVICES = 3;
export const MAX_DEVICES = 4;                       // por conta: 3 incluídos + 1 extra
export const MAX_SONG_BYTES = 1.5 * 1024 ** 3;      // 1,5 GB por música
export const MAX_FILES_PER_SONG = 64;
export const GRACE_DAYS = 5;                        // atraso tolerado antes de bloquear o download

export function findPlan(id: string): Plan | undefined {
  return PLANS.find((p) => p.id === id);
}

export function priceCents(plan: Plan, period: "mensal" | "anual", extraDevices: number): number {
  const base = period === "anual" ? plan.yearlyCents : plan.monthlyCents;
  const extra = period === "anual" ? EXTRA_DEVICE.yearlyCents : EXTRA_DEVICE.monthlyCents;
  return base + extra * Math.max(0, extraDevices);
}
