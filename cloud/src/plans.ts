// Planos da Nuvem do Palco. VALORES PROVISÓRIOS: esperando a aprovação do Matheus.
// Preços em centavos de real. Anual = 10 mensalidades.
export interface Plan {
  id: string;
  name: string;
  songs: number;           // músicas na nuvem
  devices: number;         // aparelhos (celular/tablet) incluídos
  monthlyCents: number;
  yearlyCents: number;
}

export const PLANS: Plan[] = [
  { id: "nuvem20", name: "Nuvem 20 músicas", songs: 20, devices: 1, monthlyCents: 1490, yearlyCents: 14900 },
  { id: "nuvem50", name: "Nuvem 50 músicas", songs: 50, devices: 1, monthlyCents: 2490, yearlyCents: 24900 },
  { id: "nuvem100", name: "Nuvem 100 músicas", songs: 100, devices: 2, monthlyCents: 3990, yearlyCents: 39900 },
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
