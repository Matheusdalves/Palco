// Planos do Palco. Mensais aprovados pelo Matheus em 16/12/2026; os anuais da nuvem e dos
// combos (marcados "a confirmar") ainda esperam o OK dele. Preços em centavos de real.
export interface Plan {
  id: string;
  name: string;
  pro: boolean;            // libera o Palco Pro no computador
  songs: number;           // músicas na nuvem (o próprio cliente envia)
  devices: number;         // aparelhos (celular/tablet) incluídos
  monthlyCents: number;
  yearlyCents: number;
}

export const PLANS: Plan[] = [
  { id: "pro", name: "Palco Pro", pro: true, songs: 0, devices: 0, monthlyCents: 2700, yearlyCents: 19700 },
  { id: "nuvem20", name: "Nuvem 20 músicas", pro: false, songs: 20, devices: 1, monthlyCents: 1490, yearlyCents: 14900 },   // anual a confirmar
  { id: "nuvem50", name: "Nuvem 50 músicas", pro: false, songs: 50, devices: 1, monthlyCents: 2490, yearlyCents: 24900 },   // anual a confirmar
  { id: "nuvem100", name: "Nuvem 100 músicas", pro: false, songs: 100, devices: 2, monthlyCents: 3990, yearlyCents: 39900 }, // anual a confirmar
  // Pro + nuvem: 30% de desconto na nuvem
  { id: "pro_nuvem20", name: "Pro + Nuvem 20", pro: true, songs: 20, devices: 1, monthlyCents: 3790, yearlyCents: 29900 },  // anual a confirmar
  { id: "pro_nuvem50", name: "Pro + Nuvem 50", pro: true, songs: 50, devices: 1, monthlyCents: 4490, yearlyCents: 36900 },  // anual a confirmar
  { id: "pro_nuvem100", name: "Pro + Nuvem 100", pro: true, songs: 100, devices: 2, monthlyCents: 5490, yearlyCents: 46900 }, // anual a confirmar
];

export const EXTRA_DEVICE = { monthlyCents: 490, yearlyCents: 4900 };
export const MAX_DEVICES = 4;                       // por conta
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
